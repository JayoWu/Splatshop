"""Bounded SSE readers. Only terminal model responses may dispatch editor tools."""
import json


class ProviderError(Exception):
    """Messages are safe to show in the editor."""


MAX_BYTES = 8 * 1024 * 1024
MAX_TEXT = 32000


class Preview:
    """Incremental UI text for one model output. The final answer is authoritative."""

    def __init__(self, emit):
        self.emit = emit
        self.remaining = MAX_TEXT

    def append(self, text):
        if not text or not self.remaining:
            return
        if not isinstance(text, str):
            raise ProviderError("Invalid text in response stream.")
        piece = text[:self.remaining]
        if self.emit:
            self.emit("delta", text=piece, reset=self.remaining == MAX_TEXT)
        self.remaining -= len(piece)


def events(response):
    """Read complete UTF-8 SSE events, including multiline data and keepalives."""
    budget = MAX_BYTES
    lines = []
    while True:
        raw = response.readline(budget + 1)
        budget -= len(raw)
        if budget < 0:
            raise ProviderError("Model response is too large.")
        if not raw:
            break
        line = raw.rstrip(b"\r\n")
        if line.startswith(b"data:"):
            lines.append(line[5:].removeprefix(b" "))
        elif not line and lines:
            data = b"\n".join(lines)
            lines.clear()
            if data.strip() == b"[DONE]":
                return
            try:
                event = json.loads(data)
            except ValueError:
                raise ProviderError("Invalid event in response stream.") from None
            if not isinstance(event, dict) or event.get("error") is not None:
                raise ProviderError("Model reported a streaming error.")
            yield event


def responses_stream(response, emit):
    preview = Preview(emit)
    completed = {}
    for event in events(response):
        kind = event.get("type")
        if kind == "response.output_text.delta":
            preview.append(event["delta"])
        elif kind == "response.output_item.done":
            completed[event["output_index"]] = event["item"]
        elif kind == "response.completed":
            # Use final items (including reasoning and complete arguments).
            # Never execute a partial function_call_arguments.delta.
            result = event["response"]
            if not result.get("output") and completed:
                result["output"] = [completed[k] for k in sorted(completed)]
            return result
        elif kind in ("response.incomplete", "response.failed", "error"):
            raise ProviderError("Response incomplete. Check the model and API limits.")
    raise ProviderError("Response stream ended before completion.")


def chat_stream(response, emit):
    preview = Preview(emit)
    text, calls = [], {}
    finish = None
    for event in events(response):
        for choice in event.get("choices", []):
            if choice.get("index", 0) != 0:
                continue
            if finish is not None:
                raise ProviderError("Unexpected data after final chat chunk.")
            delta = choice.get("delta", {})
            if piece := delta.get("content"):
                preview.append(piece)
                text.append(piece)
            for part in delta.get("tool_calls") or []:
                index = part["index"]
                if not isinstance(index, int) or not 0 <= index < 24:
                    raise ProviderError("Invalid streamed tool index.")
                call = calls.setdefault(index, {"id": "", "type": "function",
                                                "function": {"name": "", "arguments": []}})
                if part.get("id"):
                    call["id"] = part["id"]
                fn = part.get("function") or {}
                call["function"]["name"] += fn.get("name") or ""
                call["function"]["arguments"].append(fn.get("arguments") or "")
            finish = choice.get("finish_reason")
    if finish not in ("stop", "tool_calls") or (finish == "tool_calls") != bool(calls):
        raise ProviderError("Chat stream ended without a complete answer or tool call.")
    msg = {"role": "assistant", "content": "".join(text) or None}
    if calls:
        msg["tool_calls"] = [calls[k] for k in sorted(calls)]
        for call in msg["tool_calls"]:
            fn = call["function"]
            fn["arguments"] = "".join(fn["arguments"])
            if not call["id"] or not fn["name"] or not fn["arguments"]:
                raise ProviderError("Incomplete streamed tool call.")
    return {"choices": [{"message": msg}]}
