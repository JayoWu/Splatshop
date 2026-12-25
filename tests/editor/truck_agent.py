"""Truck P1 end-to-end test. Reuse the isolated, output-disabled SDK fixture."""
import json

from truck_sdk import KEEP, N, PRESET, ROOT, main, select_truck
from splatshop import Agent, BoxSelection, DepthSubject, EditorError
from splatshop.vision import scan_views, verify_views

OUT = ROOT / "build/editor-agent-results"


def save_views(stage, views):
    for i, view in enumerate(views):
        (OUT / f"{stage}-{i}.jpg").write_bytes(view.image)
    (OUT / f"{stage}.json").write_text(json.dumps([v.summary() for v in views], indent=2))


def check_reviews(editor, key, config):
    original = editor.state()
    # A real edit on the redo branch must survive a declined proposal.
    editor.call("layer_rename", id=key, name="Recoverable")
    editor.undo()
    before = editor.state()
    with editor.transaction("Trial", review=True) as tx:
        select_truck(tx, key, config)
    ticket = tx.result["reviewId"]
    selected = editor.call("selection_inspect", id=key)
    assert selected["selected"] == KEEP and selected["live"] == N
    assert selected["projected"] == KEEP and 0 < selected["coverage"] < 1
    # A later edit must not be automatically reverted.
    editor.call("layer_rename", id=key, name="User edit")
    try:
        editor.finish_review(ticket, accept=False)
    except EditorError as err:
        assert "latest" in str(err)
    else:
        raise AssertionError("Review rolled back someone else's edit")
    assert editor.state()["scene"]["layers"][0]["name"] == "User edit"
    editor.undo()
    editor.undo()
    assert editor.selection_state(key)["selected"] == 0
    editor.call("layer_rename", id=key, name="Recoverable")
    editor.undo()
    assert editor.state() == before
    with editor.transaction("Decline", review=True) as tx:
        select_truck(tx, key, config)
    editor.finish_review(tx.result["reviewId"], accept=False)
    assert editor.state() == before
    editor.redo()
    assert editor.state()["scene"]["layers"][0]["name"] == "Recoverable"
    editor.undo()
    assert original["camera"] == editor.state()["camera"]
    print("Guarded rollback preserved the newer edit and restored an existing redo branch.", flush=True)


def check_signature(editor, key, config):
    with editor.transaction("Fixture selection") as tx:
        select_truck(tx, key, config)
    first = editor.call("selection_inspect", id=key)
    moved = [row[:] for row in config["worldRows"]]
    moved[0][3] += .02
    editor.layer_set(key, transform=moved)
    second = editor.call("selection_inspect", id=key)
    assert first["signature"] != second["signature"] and first["selected"] == second["selected"] == KEEP
    try:
        editor.call("selection_keep", id=key, expectedSelected=KEEP, expectedLive=N,
                    expectedSignature=first["signature"])
    except EditorError as exc:
        assert "signature" in str(exc).lower(), exc
    else:
        raise AssertionError("A different geometry with the same count passed")
    assert editor.selection_state(key)["live"] == N
    editor.undo()
    assert editor.call("selection_inspect", id=key)["signature"] == first["signature"]
    editor.undo()
    print("Stale selection with an identical count rejected", flush=True)


def reference(config):
    for coords in [config["min"] + config["max"], *config["includeBoxes"]]:
        pairs = list(zip(coords[:3], coords[3:]))
        yield dict(center=[(a+b)/2 for a, b in pairs], size=[b-a for a, b in pairs])


def verify_agent(editor, key, config):
    before = editor.state()
    # A first proposal deliberately misses the scene. The second uses only
    # calibrated ground and live depth. No annotated boxes enter the planner.
    class Retry:
        def propose(self, views, feedback):
            if not feedback:
                return [dict(center=[500, 500, 500], size=[.01, .01, .01])]
            assert any("empty selection" in text for text in feedback)
            return DepthSubject(ground_z=0).propose(views, ())

    result = Agent(editor).run(Retry(), key, mode="isolate")
    (OUT / "agent.json").write_text(json.dumps(result.summary(), indent=2))
    assert result.status == "isolated", result.events
    assert len([e for e in result.events if e["phase"] == "proposal"]) == 2
    save_views("candidate", result.candidate)
    save_views("result", result.after)
    assert not verify_views(result.after)
    kept = editor.selection_state(key)
    assert 0 < kept["live"] == kept["selected"] < N
    assert editor.state()["camera"] == before["camera"]
    assert editor.state()["scene"]["undoSteps"] == before["scene"]["undoSteps"] + 1
    # A clean capture without selection coloring, then undo both display and agent edits.
    editor.call("selection_clear", id=key)
    save_views("clean", scan_views(editor, key))
    editor.undo()
    assert editor.selection_state(key) == kept
    editor.undo()
    restored = editor.selection_state(key)
    assert restored["live"] == N and restored["selected"] == restored["deleted"] == 0
    editor.redo()
    assert editor.selection_state(key) == kept
    editor.undo()
    print("Depth-based retry, guarded isolate, three-view recheck, one-step undo/redo", kept["live"], flush=True)
    # Compare to the hand-calibrated baseline and reject after editing to test late rollback.
    baseline = editor.state()
    # Evaluate set overlap, not just similar point counts. The hand-marked
    # reference is only used here, after the independent depth-based run.
    proposed = [e for e in result.events if e["phase"] == "proposal"][-1]["boxes"]
    with editor.transaction("Measure reference minus proposal", review=True) as measure:
        select_truck(measure, key, config)
        for box in proposed:
            measure.call("select_box", id=key, mode="subtract", **box)
    overlap = KEEP - editor.selection_state(key)["selected"]
    editor.finish_review(measure.result["reviewId"], accept=False)
    metrics = dict(retained=kept["live"], reference=KEEP, intersection=overlap,
                   iou=overlap/(KEEP+kept["live"]-overlap), referenceRecall=overlap/KEEP,
                   referencePrecision=overlap/kept["live"])
    print("Overlap with hand-marked boxes", metrics, flush=True)
    (OUT / "comparison.json").write_text(json.dumps(metrics, indent=2))
    assert metrics["iou"] > .90 and editor.state() == baseline
    rejected = Agent(editor).run(BoxSelection(list(reference(config))), key, mode="isolate",
                                 reviewer=lambda phase, views: phase != "result")
    assert rejected.status == "rejected" and rejected.after[0].evidence["live"] == KEEP
    assert editor.state() == baseline and editor.selection_state(key) == restored
    (OUT / "rollback.json").write_text(json.dumps(rejected.summary(), indent=2))
    print("Reference", KEEP, "rejected after verification. Camera, history and all", N, "Gaussians restored.", flush=True)


def run(editor, path):
    assert not editor.state()["scene"]["layers"]
    config = json.loads(PRESET.read_text())
    layer = editor.import_scene(path.name, timeout=90)
    key = layer["id"]
    assert layer["count"] == N
    editor.layer_set(key, transform=config["worldRows"])
    editor.camera_set(target=config["target"], yaw=config["yaw"], pitch=config["pitch"],
                      radius=config["radius"] * 1.65)
    editor.call("render_set", grid=False, axes=False, renderer="3dgs")
    initial = editor.state()
    views = scan_views(editor, key)
    save_views("before", views)
    (OUT / "depth.json").write_text(json.dumps([dict(camera=v.camera, depth=v.depth) for v in views]))
    assert editor.state() == initial
    print("RGB and numerical depth captured from three angles", flush=True)
    check_reviews(editor, key, config)
    check_signature(editor, key, config)
    verify_agent(editor, key, config)


if __name__ == "__main__":
    main(run, OUT)
