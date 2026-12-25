"""Agent review and rollback contracts, using the SDK and a simulated MCP editor."""
from copy import deepcopy
import json
import unittest
from unittest.mock import Mock

from test_vision import Scene
from splatshop import Agent, BoxSelection, CurrentSelection, Editor, EditorError


BOX = {"center": [1, 2, 3], "size": [4, 5, 6]}


class ReviewScene(Scene, Editor):
    """Run real scans and SDK transactions, replacing only editor-side operations."""

    def __init__(self):
        Scene.__init__(self)
        Editor.__init__(self, port=45678, token="x"*32)
        self.transactions = []
        self.decisions = []
        self.pending = None
        self.change_mask = False

    def call(self, name, **args):
        if name == "transaction_finish":
            if not self.pending or args["reviewId"] != self.pending[0]:
                raise EditorError("Review is no longer the latest edit.")
            self.decisions.append(args["action"])
            if args["action"] == "discard":
                self.evidence = self.pending[1]
            self.pending = None
            return {}
        if name != "editor_transaction":
            return super().call(name, **args)
        if not args["review"] or self.pending:
            raise AssertionError("Expected one pending review at a time.")
        if args["expectedSelection"] != {"id": 5, "signature": self.evidence["signature"]}:
            raise EditorError("Stale selection.")

        proposed = deepcopy(self.evidence)
        for command in args["commands"]:
            fields = command["arguments"]
            if command["name"] == "select_box" and fields["id"] == 5:
                proposed.update(signature="b"*16, selected=700, projected=650)
            elif command["name"] == "selection_keep":
                if fields != dict(id=5, expectedLive=proposed["live"], expectedSelected=proposed["selected"],
                                  expectedSignature=proposed["signature"]):
                    raise AssertionError("Keep requires the reviewed selection.")
                proposed.update(live=proposed["selected"], signature="c"*16)
                if self.change_mask:
                    proposed["mask"][17], proposed["mask"][18] = proposed["mask"][18], proposed["mask"][17]
            else:
                raise AssertionError(command)
        self.transactions.append(args["commands"])
        ticket = len(self.transactions)
        self.pending = ticket, self.evidence
        self.evidence = proposed
        return {"changed": True, "reviewId": ticket}


class AgentTests(unittest.TestCase):
    def setUp(self):
        self.editor = ReviewScene()
        self.agent = Agent(self.editor)
        self.skill = BoxSelection([BOX])
        self.original = deepcopy(self.editor.evidence)

    def test_invalid_proposals_never_reach_the_editor(self):
        for boxes in ([], [BOX]*32, [BOX, {"center": [0, 0, 0]}], [dict(BOX, id=9)],
                      [dict(BOX, mode="subtract")], [dict(BOX, name="selection_keep")]):
            with self.subTest(boxes=boxes), self.assertRaises(ValueError):
                self.agent.run(BoxSelection(boxes), 5, mode="isolate")
        self.assertEqual(self.editor.transactions, [])

    def test_progress_is_detached_and_interruptible(self):
        events = []

        def report(snapshot):
            events.append(deepcopy(snapshot))
            json.dumps(snapshot, allow_nan=False)
            snapshot.clear()

        result = self.agent.run(self.skill, 5, mode="isolate", progress=report)
        self.assertEqual(result.status, "isolated")
        self.assertEqual([e["phase"] for e in events], [
            "before", "observed", "propose", "candidate", "checked", "apply", "result", "verified"])
        self.assertEqual(events[4]["selected"], 700)
        self.assertEqual(len(events[-1]["views"]), 3)
        self.assertNotIn("image", str(events))

        def interrupt(event):
            if event["phase"] == "checked":
                raise RuntimeError("interrupted")

        with self.assertRaisesRegex(RuntimeError, "interrupted"):
            self.agent.run(self.skill, 5, progress=interrupt)
        self.assertIsNone(self.editor.pending)
        self.assertEqual(self.editor.decisions[-1], "discard")

    def test_default_preview_discards_and_select_accepts(self):
        skill = BoxSelection([BOX, dict(BOX, degrees=[0, 45, 0])])
        preview = self.agent.run(skill, 5)
        self.assertEqual(preview.status, "preview")
        self.assertEqual(preview.candidate[0].evidence["selected"], 700)
        self.assertEqual(self.editor.evidence, self.original)
        self.assertEqual(self.editor.decisions, ["discard"])
        self.assertEqual([c["arguments"]["mode"] for c in self.editor.transactions[0]], ["replace", "add"])
        selected = self.agent.run(skill, 5, mode="select")
        self.assertEqual(selected.status, "selected")
        self.assertEqual(self.editor.decisions, ["discard", "accept"])
        self.assertEqual(self.editor.evidence["selected"], 700)
        self.assertEqual(self.editor.evidence["live"], 1000)

    def test_isolate_replays_reviewed_boxes_and_keep_in_one_edit(self):
        stages = []

        def approve(stage, views):
            stages.append(stage)
            self.assertTrue(all(v.image.startswith(b"\xff\xd8") for v in views))
            views[0].evidence.clear()  # A reviewer cannot rewrite the evidence used for keep.
            return True

        report = self.agent.run(self.skill, 5, mode="isolate", reviewer=approve)
        self.assertEqual(stages, ["candidate", "result"])
        self.assertEqual(report.status, "isolated")
        self.assertEqual(self.editor.decisions, ["discard", "accept"])
        first, final = self.editor.transactions
        self.assertEqual(first, final[:-1])
        self.assertEqual(final[-1]["name"], "selection_keep")
        self.assertEqual(self.editor.evidence["live"], 700)
        summary = json.loads(json.dumps(report.summary(), allow_nan=False))
        self.assertEqual(summary["after"][0]["evidence"]["selected"], 700)
        self.assertNotIn("mask", summary["candidate"][0]["evidence"])

    def test_decline_or_exception_discards_at_either_stage(self):
        for stage, count in (("candidate", 1), ("result", 2)):
            for raises in (False, True):
                with self.subTest(stage=stage, raises=raises):
                    def review(phase, views):
                        if phase == stage and raises:
                            raise RuntimeError("review interrupted")
                        return phase != stage

                    editor = ReviewScene()
                    agent = Agent(editor)
                    if raises:
                        with self.assertRaisesRegex(RuntimeError, "review interrupted"):
                            agent.run(self.skill, 5, mode="isolate", reviewer=review)
                    else:
                        report = agent.run(self.skill, 5, mode="isolate", reviewer=review)
                        self.assertEqual(report.status, "rejected")
                    self.assertEqual(editor.decisions, ["discard"]*count)
                    self.assertEqual(editor.evidence, self.original)

    def test_changed_projection_after_keep_rolls_back_even_with_matching_counts(self):
        self.editor.change_mask = True
        review = Mock(return_value=True)
        report = self.agent.run(self.skill, 5, mode="isolate", reviewer=review)
        self.assertEqual(report.status, "rejected")
        self.assertEqual(report.after[0].evidence["live"], report.candidate[0].evidence["selected"])
        self.assertTrue(report.events[-1]["reasons"])
        review.assert_called_once()
        self.assertEqual(self.editor.decisions, ["discard", "discard"])
        self.assertEqual(self.editor.evidence, self.original)

    def test_retries_are_bounded_and_receive_feedback(self):
        for limit in (0, 5, True):
            with self.assertRaises(ValueError):
                Agent(self.editor, max_attempts=limit)
        skill = Mock()
        skill.propose.return_value = [BOX]
        report = Agent(self.editor, max_fraction=.5, max_attempts=3).run(skill, 5, mode="isolate")
        self.assertEqual(report.status, "rejected")
        self.assertEqual(skill.propose.call_count, 3)
        self.assertEqual([bool(c.args[1]) for c in skill.propose.call_args_list], [False, True, True])
        self.assertEqual(self.editor.decisions, ["discard"]*3)
        self.assertEqual(self.editor.evidence, self.original)

    def test_empty_or_full_current_selection_cannot_remove_background(self):
        for selected in (0, 1000):
            editor = ReviewScene()
            editor.evidence.update(selected=selected, projected=selected)
            if not selected:
                editor.evidence.update(rect=None, coverage=0, mask=["0"*64]*36)
            report = Agent(editor, max_fraction=1).run(CurrentSelection(), 5, mode="isolate")
            self.assertEqual(report.status, "rejected")
            self.assertEqual(editor.transactions, [])

    def test_stale_selection_stops_even_when_count_matches(self):
        def propose(views, feedback):
            self.editor.evidence.update(signature="d"*16)
            return [BOX]

        with self.assertRaisesRegex(EditorError, "Stale selection"):
            self.agent.run(Mock(propose=propose), 5, mode="isolate")
        self.assertEqual(self.editor.transactions, [])
        self.assertEqual(self.editor.evidence["signature"], "d"*16)

    def test_expired_review_stops_without_undoing_a_later_edit(self):
        def another_edit(phase, views):
            self.editor.pending = None
            self.editor.evidence.update(signature="e"*16)
            return True

        with self.assertRaisesRegex(EditorError, "latest edit"):
            self.agent.run(self.skill, 5, mode="isolate", reviewer=another_edit)
        self.assertEqual(len(self.editor.transactions), 1)
        self.assertEqual(self.editor.evidence["signature"], "e"*16)


if __name__ == "__main__":
    unittest.main()
