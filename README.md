# Watchtower

AI-powered assistant for HPC cluster environments (Slurm).

## Features

- **Autonomous Agent**: Multi-step reasoning with tool calling (OpenAI-compatible API)
- **Interactive CLI**: Chat interface with readline, command history, markdown rendering, pager
- **Hybrid KB Search**: Vector (embedding) + keyword (ripgrep) dual retrieval with BM25 IDF, score-normalized fusion, multi-query de-duplication
- **FAQ-Aware Indexing**: Structured Q&A splitting for FAQ.md, metadata filtering by type (`faq`/`docs`/`rules`)
- **Slurm Tools**: Pure `--json` output from `squeue`/`sinfo`/`sacct` with binary path verification
- **Sbatch Lint**: Rule-based sbatch script compliance checking (NVMe storage, no bash loops)
- **System Tools**: Disk usage, quota checks
- **MCP Integration**: Model Context Protocol for external tools
- **Pure C11**: Minimal dependencies, highly portable

## Design

**Stack:** C11 + CMake. Layered with a single public header (`watchtower.h`) and flat `src/` translation units. No C++ or runtime VM required — self-contained binary runs on any Linux login node.

**Tools as plugins.** Built-in tools and MCP external tools share the same registration interface (`AgentTool` + handler function pointer). Adding a tool means writing one `.c` file and calling `agent_register_tool()`. No core code changes.

**Libraries over hand-rolled where it matters.** TOML parsing delegates to `tomlc99`; JSON handling uses `cJSON`; HTTP transport uses libcurl when `USE_CURL=ON`. Optional ripgrep accelerates file listing (replacing `find`) and keyword search pre-filtering (replacing `strcasestr` scans). readline and OpenSSL are compile-time options.

**Separate data from code.** No cluster-specific names, hostnames, or credentials in source. All identity lives in `kb/` markdown and `config/`. The binary is generic across any Slurm cluster.

## Building

```bash
mkdir -p build && cd build
cmake .. -DUSE_CURL=ON -DUSE_READLINE=ON
make -j$(nproc)
```

CMake fetches `tomlc99` and `cJSON` during configure. With `USE_CURL=ON`, install the libcurl development package for your platform first.

### CMake Options

| Option | Default | Description |
|--------|---------|-------------|
| `USE_CURL` | ON | Use libcurl for HTTP requests |
| `USE_OPENSSL` | ON | Use OpenSSL for HTTPS (alternative to curl) |
| `USE_READLINE` | ON | Readline for interactive input |
| `BUILD_STATIC` | OFF | Build static binary |

## Configuration

Edit `config/config.toml`:

```toml
[api]
url = "https://api.openai.com/v1/chat/completions"
model = "gpt-4"
key = "your-api-key-here"

[embedding]
url = "https://api.openai.com/v1/embeddings"
model = "text-embedding-3-small"
# key = ""               # falls back to api.key if empty

[paths]
prompts_dir = "./config/prompts"
kb_dir = "./kb"

[security]
read_only = true
timeout_ms = 5000

[mcp]
enabled = false
```

### Customizing the System Prompt

Edit `config/prompts/system.txt`. The agent loads it at startup. Add rules, tone guidance, or domain-specific instructions.

## Usage

### Interactive mode

```bash
./build/watchtower
```

### One-shot quick mode

```bash
./build/watchtower -q "How to check disk usage?"
./build/watchtower --quick "What does OOM mean for Slurm jobs?"
```

### Build vector index

```bash
./build/watchtower --index
```

### CLI Commands

| Command | Description |
|---------|-------------|
| `/help` | Show help |
| `/status` | System status (Slurm nodes, queue, disk) |
| `/config` | Show current configuration |
| `/history` | Show conversation history |
| `/clear` | Clear conversation history |
| `/build-index` | Build/rebuild vector database index |
| `/exit` | Exit |

## Built-in Tools

| Tool | Description |
|------|-------------|
| `kb_search` | Multi-query KB search (vector + keyword fusion). Supports `filter` (`faq`/`docs`/`rules`) |
| `slurm` | Unified Slurm query (`squeue`/`sinfo`/`sacct`/`scontrol`), returns pure JSON |
| `sbatch_lint` | Check sbatch script against cluster rules (NVMe, bash loops, permissions) |
| `read_file` | Read local files with line numbers, offset/limit pagination |
| `search` | Search files by name (`find` + fuzzy scoring) |
| `system_disk_usage` | Check disk usage for a path |
| `system_quota` | Check user quota |

## Knowledge Base

Place `.md` files in `kb/`. The agent indexes them on `/build-index`. FAQ-aware chunking splits `FAQ.md` on `## Q` headers.

### Rule files

- `kb/sbatch_rules.md` — Rules for `sbatch_lint` tool. Add rules by appending sections.

## Project Structure

```
watchtower/
├── include/
│   └── watchtower.h       # All declarations
├── src/
│   ├── main.c              # CLI, --quick/--index/--message modes
│   ├── agent.c             # Agent loop, tool registry
│   ├── config.c            # TOML config
│   ├── util.c              # Memory utils, is_text_file, read_file_content, exec_shell_cmd
│   ├── json.c              # JSON parse/build/repair, extract_string_value
│   ├── fs.c                # read_file_json, search_json (find + fuzzy)
│   ├── slurm.c             # squeue/sinfo/sacct --json wrappers + binary verification
│   ├── sbatch_lint.c       # Sbatch script rule checker
│   ├── system.c            # Disk usage, quota
│   ├── prompt.c            # Prompt file loading
│   ├── http.c              # HTTP POST (curl or OpenSSL)
│   ├── kb.c                # Hybrid search, multi-query fusion
│   ├── rg.c                # Keyword search with BM25 IDF
│   ├── embedding.c         # Embedding API client
│   ├── vector_db.c         # Vector DB, FAQ-aware chunking, metadata filtering
│   ├── query_expand.c      # Query keyword extraction (CN/EN)
│   ├── md_render.c         # Markdown → terminal rendering
│   ├── pager.c             # Scrollable pager for long output
│   ├── chat_history.c      # In-memory conversation history
│   ├── mcp.c               # MCP client
│   └── tools.c             # Legacy tool execution
├── config/
│   ├── config.toml         # User config
│   └── prompts/system.txt  # System prompt (editable)
├── kb/                     # Knowledge base markdown files
└── CMakeLists.txt
```

## License

MIT
