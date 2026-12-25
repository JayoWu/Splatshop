"""Bounded foreground editing with multi-view checks and editor-owned rollback."""
from __future__ import annotations

from contextlib import contextmanager
from copy import deepcopy
from dataclasses import dataclass, field
from typing import Callable, Iterator, Literal, Sequence

from ..client import Editor, EditorError, Object
from ..skills import Skill
from ..vision import Observation, scan_views, verify_views

Mode = Literal["preview", "select", "isolate"]
Reviewer = Callable[[str, Sequence[Observation]], bool]
Progress = Callable[[Object], None]


@dataclass
class Run:
    status: str = "rejected"
    events: list[Object] = field(default_factory=list)
    before: list[Observation] = field(default_factory=list, repr=False)
    candidate: list[Observation] = field(default_factory=list, repr=False)
    after: list[Observation] = field(default_factory=list, repr=False)

    def summary(self) -> Object:
        return {"status": self.status, "events": self.events, **{
            key: [v.summary() for v in getattr(self, key)] for key in ("before", "candidate", "after")}}


@dataclass
class _Review:
    accept: bool = False


class SelectionRuntime:
    """Run a trusted local skill. The default preview always restores the prior history.

    A skill proposes only boxes on one layer. A reviewer may inspect the actual
    JPEG bytes or reject a result. Neither callback receives an editor handle.
    No external model, file writes or network service are configured here.
    """

    def __init__(self, editor: Editor, *, min_coverage: float = .005, min_projected: float = .7,
                 max_fraction: float = .9, max_attempts: int = 2) -> None:
        if type(max_attempts) is not int or not 1 <= max_attempts <= 4:
            raise ValueError("Use 1 to 4 attempts.")
        if not (0 < max_fraction <= 1 and 0 <= min_coverage <= 1 and 0 <= min_projected <= 1):
            raise ValueError("Invalid validation thresholds.")
        self.editor = editor
        self.max_attempts = max_attempts
        self.max_fraction = max_fraction
        self.min_coverage = min_coverage
        self.min_projected = min_projected

    @contextmanager
    def _trial(self, initial: Object, boxes: Sequence[Object], keep: Object | None = None) -> Iterator[_Review]:
        layer = initial["id"]
        review = _Review()
        if len(boxes) > 31:
            raise ValueError("Use at most 31 selection boxes.")
        with self.editor.transaction("Isolate foreground" if keep else "Review foreground",
                                     review=True, expected_selection=initial) as tx:
            for i, box in enumerate(boxes):
                if not isinstance(box, dict) or not {"center", "size"} <= box.keys() or (
                        box.keys() - {"center", "size", "degrees"}):
                    raise ValueError("Expected center, size and optional degrees only.")
                tx.call("select_box", id=layer, mode="add" if i else "replace", **box)
            if keep:
                tx.call("selection_keep", id=layer, expectedLive=keep["live"],
                        expectedSelected=keep["selected"], expectedSignature=keep["signature"])
        assert tx.result is not None
        ticket = tx.result.get("reviewId")
        if tx.result["changed"] and not ticket:
            raise EditorError("Missing review ID. Inspect the editor before continuing.")
        try:
            yield review
        except BaseException:
            review.accept = False
            raise
        finally:
            if ticket:
                self.editor.finish_review(ticket, accept=review.accept)

    def _check(self, views: list[Observation]) -> list[str]:
        return verify_views(views, min_coverage=self.min_coverage, min_projected=self.min_projected)

    def run(self, skill: Skill, layer_id: int, *, mode: Mode = "preview",
            reviewer: Reviewer | None = None, expected_signature: str | None = None,
            progress: Progress | None = None) -> Run:
        """Observe, propose, test, optionally replan, and verify the committed outcome.

        Select and isolate require explicit modes. Isolate replays the reviewed
        proposal and guarded keep together so one undo restores the entire scene.
        Progress receives independent, image-free snapshots at safe boundaries.
        Raising during a trial discards it just like a failed review.
        """
        if mode not in ("preview", "select", "isolate"):
            raise ValueError("Use preview, select or isolate.")
        if type(layer_id) is not int or layer_id < 0:
            raise ValueError("Invalid 3DGS layer ID.")
        def notify(phase: str, views: Sequence[Observation] = (), **details) -> None:
            if not progress:
                return
            if views:
                evidence = views[0].evidence
                details.update(selected=evidence["selected"], live=evidence["live"], views=[
                    dict(yaw=v.camera["yaw"], coverage=v.evidence["coverage"],
                         projected=v.evidence["projectedFraction"], depth=v.depth["maskDepthFraction"])
                    for v in views])
            progress(deepcopy(dict(phase=phase, **details)))

        notify("before")
        report = Run(before=scan_views(self.editor, layer_id))
        notify("observed", report.before)
        initial = report.before[0].evidence
        if expected_signature is not None and initial["signature"] != expected_signature:
            raise EditorError("The selection changed since preview. Inspect the layer again.")
        feedback: list[str] = []
        for attempt in range(1, self.max_attempts + 1):
            notify("propose", attempt=attempt)
            proposal = skill.propose(deepcopy(report.before), tuple(feedback))
            if proposal is None:
                notify("no_proposal", reasons=feedback or ["No candidate was proposed."])
                break
            boxes = deepcopy(list(proposal))
            report.events.append({"phase": "proposal", "attempt": attempt, "boxes": boxes})
            notify("candidate", boxes=len(boxes))
            with self._trial(initial, boxes) as trial:
                views = report.candidate = scan_views(self.editor, layer_id)
                feedback = self._check(views)
                chosen = views[0].evidence
                if not boxes and chosen["signature"] != initial["signature"]:
                    raise EditorError("The original selection has changed.")
                if chosen["live"] != initial["live"]:
                    raise EditorError("Layer changed during review.")
                if chosen["selected"] > chosen["live"] * self.max_fraction:
                    feedback.append("Selection exceeds the permitted layer fraction.")
                if mode == "isolate" and chosen["selected"] == chosen["live"]:
                    feedback.append("There is no background to remove.")
                if not feedback and reviewer and reviewer("candidate", deepcopy(views)) is not True:
                    notify("checked", views, reasons=["Candidate declined by reviewer."])
                    report.events.append({"phase": "declined", "stage": "candidate"})
                    return report
                notify("checked", views, reasons=feedback)
                report.events.append({"phase": "checked", "attempt": attempt, "reasons": feedback,
                                      "selected": chosen["selected"], "signature": chosen["signature"]})
                if feedback:
                    continue
                if mode != "isolate":
                    trial.accept = mode == "select"
                    report.status = "selected" if trial.accept else "preview"
                    return report

            # The first trial is discarded. Replay with the reviewed signature
            # inside a single native transaction, then check what was retained.
            notify("apply")
            with self._trial(initial, boxes, chosen) as final:
                notify("result")
                after = report.after = scan_views(self.editor, layer_id)
                problems = self._check(after)
                for old, new in zip(views, after):
                    now = new.evidence
                    if (now["live"] != chosen["selected"] or now["selected"] != now["live"]
                            or old.camera != new.camera or old.evidence["mask"] != now["mask"]):
                        problems.append("Retained count, camera or projected foreground changed.")
                        break
                if not problems and reviewer and reviewer("result", deepcopy(after)) is not True:
                    problems.append("Result declined by reviewer.")
                report.events.append({"phase": "verified", "reasons": problems})
                notify("verified", after, reasons=problems)
                if not problems:
                    final.accept = True
                    report.status = "isolated"
                return report
        return report
