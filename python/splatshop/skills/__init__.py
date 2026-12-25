"""Trusted, reusable foreground selection strategies."""
from .selection import BoxSelection, CurrentSelection, DepthSubject, Skill
from .registry import SkillRegistry, default_registry

__all__ = ["BoxSelection", "CurrentSelection", "DepthSubject", "Skill", "SkillRegistry", "default_registry"]
