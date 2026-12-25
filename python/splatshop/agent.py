"""Public task entry point used by the SDK, CLI and embedded assistant."""
from __future__ import annotations

from .client import Editor, Object
from .skills import Skill, SkillRegistry, default_registry
from .runtime import Mode, Progress, Reviewer, Run, SelectionRuntime


class Agent:
    def __init__(self, editor: Editor, *, registry: SkillRegistry | None = None,
                 min_coverage: float = .005, min_projected: float = .7,
                 max_fraction: float = .9, max_attempts: int = 2) -> None:
        self.editor = editor
        self.registry = registry if registry is not None else default_registry()
        self.runtime = SelectionRuntime(editor, min_coverage=min_coverage, min_projected=min_projected,
                                        max_fraction=max_fraction, max_attempts=max_attempts)

    def list_skills(self) -> list[Object]:
        return self.registry.catalog()

    def run(self, skill: Skill | str, layer_id: int, *, mode: Mode = "preview",
            parameters: Object | None = None, reviewer: Reviewer | None = None,
            expected_signature: str | None = None, progress: Progress | None = None) -> Run:
        """Accept either an existing planner or an explicitly registered name."""
        if isinstance(skill, str):
            skill = self.registry.create(skill, parameters)
        elif parameters is not None:
            raise ValueError("Use parameters only with a registered skill name.")
        return self.runtime.run(skill, layer_id, mode=mode, reviewer=reviewer,
                                expected_signature=expected_signature, progress=progress)
