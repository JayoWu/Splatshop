# Splatshop development

## Windows shell

- Prefer PowerShell 7 (`pwsh.exe`) for Windows PowerShell commands.
- Do not use Windows PowerShell 5.1 (`powershell.exe`) unless a legacy Windows-only module requires it.
- When the command tool supports explicit shell selection, select `pwsh`.

## Extension points

Start with [the architecture guide](docs/architecture/overview.md). Pick the narrowest applicable interface. For each new feature, decide whether agents need to query or execute it independently. Follow the [MCP tool registration guide](docs/mcp/development.md) for public tools and resources.

- Keep live scene access on the editor thread. GUI actions and Editor API operations share native state transitions, validation and undo. Document units and selection scope. Preserve no-op history and reject stale edits.
- Register public operations in the Editor API. Registration must work with a null editor for `--mcp-catalog`. Update `scripts/mcp_contract.json`, Assistant routing, consent checks and tests for intentional contract changes. Review transaction and job membership separately. Keep protocols free of scene logic.
- Register a Gaussian renderer in `src/render/RenderBackendRegistry.h`. Declare and test its capabilities, constraints and mode transitions. Reuse `render_set` and the render state resource.
- Run long computation through Lab providers with explicit inputs, resource limits and approval. Keep code execution, filesystem enrollment and package installation out of public MCP. Apply reviewed candidates through the editor transaction path.
- Keep reusable workflows in the SDK or versioned Lab skills. Test rejection, cancellation and stale inputs along with the success path.

## Verification

Run `python -B tests/architecture/test_contract.py` and the applicable checks in [testing.md](docs/architecture/testing.md). For GPU tests use a separate build directory and an isolated editor. Keep generated models, snapshots, credentials and build output out of commits.
