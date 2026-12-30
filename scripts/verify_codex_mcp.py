"""Compare Splatshop's native catalog with discovery in a fresh, configured Codex process.

No model turns, config writes or editor launches are needed for discovery.
"""
from __future__ import annotations

import argparse
import json
import queue
import shutil
import subprocess
import threading
import time

from splatshop_mcp_bridge import Bridge, ROOT, compare_catalogs, validate_catalog


class Codex:
    def __init__(self):
        cli = shutil.which("codex")
        if not cli:
            raise RuntimeError("Install Codex CLI and run this check from a trusted Splatshop checkout.")
        self.process = subprocess.Popen([cli, "app-server", "--listen", "stdio://"], cwd=ROOT,
                                        stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.DEVNULL, text=True, encoding="utf-8")
        self.replies = queue.Queue()
        self.sequence = 0
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        try:
            for line in self.process.stdout:
                message = json.loads(line)
                if "id" in message:
                    self.replies.put(message)
        finally:
            self.replies.put(None)

    def send(self, **message):
        self.process.stdin.write(json.dumps(message, separators=(",", ":")) + "\n")
        self.process.stdin.flush()

    def request(self, method, **params):
        self.sequence += 1
        self.send(method=method, params=params, id=self.sequence)
        try:
            reply = self.replies.get(timeout=60)
        except queue.Empty:
            raise RuntimeError(f"Codex timed out on {method}") from None
        if not reply or reply.get("id") != self.sequence or "method" in reply:
            raise RuntimeError(f"Unexpected Codex response to {method}")
        if "error" in reply:
            raise RuntimeError(f"{method}: {reply['error']['message']}")
        return reply["result"]

    def close(self):
        self.process.stdin.close()
        try:
            self.process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait()


def discover(client, thread):
    deadline = time.monotonic() + 35
    while True:
        page = client.request("mcpServerStatus/list", serverName="splatshop", detail="full", **thread)
        matches = [s for s in page["data"] if s["name"] == "splatshop"]
        if len(matches) == 1 and matches[0]["tools"]:
            return matches[0]
        if time.monotonic() >= deadline:
            raise RuntimeError("No Splatshop tools in Codex. Check project trust, 'codex mcp get splatshop', "
                               "the Python command and the compiled editor.")
        time.sleep(1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--live", action="store_true", help="Also call editor_state and experiment_session "
                        "in an ephemeral thread. This can open a configured editor.")
    options = parser.parse_args()
    bridge = Bridge(allow_launch=False)
    validate_catalog(bridge.catalog, selector=True)
    client = Codex()
    try:
        client.request("initialize", clientInfo={"name": "splatshop_check", "version": "1.0"},
                       capabilities={"experimentalApi": True})
        client.send(method="initialized")
        # The global inventory can omit project-scoped MCP servers. Reuse the
        # live connection created for this checkout, without starting a turn.
        result = client.request("thread/start", cwd=str(ROOT), ephemeral=True)
        thread = {"threadId": result["thread"]["id"]}
        status = discover(client, thread)
        # Codex may add optional null fields. Compare all fields emitted by the native registry.
        inventory = {}
        for key, entries in (("tools", status["tools"].values()), ("resources", status["resources"])):
            fields = set().union(*(item.keys() for item in bridge.catalog[key]))
            inventory[key] = [{k: item.get(k) for k in fields} for item in entries]
        compare_catalogs(bridge.catalog, inventory)
        print(f"Codex splatshop: {len(inventory['tools'])} tools, {len(inventory['resources'])} resources. "
              f"All definitions match {bridge.exe}.")
        if options.live:
            for name in ("editor_state", "experiment_session"):
                reply = client.request("mcpServer/tool/call", server="splatshop", tool=name, arguments={}, **thread)
                if reply.get("isError") or not reply.get("content"):
                    raise RuntimeError(f"Codex could not read {name}")
                print(f"Codex {name}: OK")
    finally:
        client.close()


if __name__ == "__main__":
    main()
