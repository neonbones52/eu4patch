# Code from Bellows

Files in this folder come from **Bellows** by Happy Dwarf Team, https://github.com/happy-dwarf-team/bellows
(commit `48286ee`, 2026-12-07), licensed under the MIT License: [LICENSE](LICENSE).

Each file keeps its original path under `src/`. A file we changed starts with a comment "Modified for EU4Perf" that
says what was changed and when; files without it are unchanged.

| file | what |
|---|---|
| `src/modules/knowledge_index_core.hpp` | unchanged |
| `src/modules/knowledge_index.cpp` | ported from Anvil's API to EU4Perf's (signatures, MinHook, `src/MidHook`); no sampled check or rollback |
