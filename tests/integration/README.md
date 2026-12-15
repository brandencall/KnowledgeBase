# Integration tests (RAG pipeline)

End-to-end tests that exercise the real RAG flow:

1. chunk files (`CodeChunker` / `TextChunker`)
2. embed chunks with a **real embedding model** (Hugging Face Text Embeddings Inference, OpenAI-compatible `/v1/embeddings`)
3. store vectors in a **real Qdrant** instance
4. query Qdrant and verify/rate results

## Requirements

- Docker + Docker Compose (the suite manages containers automatically)
- Your user must be able to access the Docker daemon (`docker info` works). If not, add your user to the `docker` group (requires sudo and a re-login), or set `KB_IT_DOCKER_CMD` to an authorized command such as `sudo -n docker`.
- Network access on first run to pull the Qdrant/TEI images and the embedding model (`BAAI/bge-small-en-v1.5` by default)

## Run

```sh
cmake -S . -B build -DKB_BUILD_TESTS=ON -DKB_BUILD_INTEGRATION_TESTS=ON
cmake --build build -j4
ctest --test-dir build --output-on-failure -L integration
```

For verbose output (shows the printed query/result blocks inline):

```sh
ctest --test-dir build -L integration -V
# or run the binary directly:
./build/tests/integration/kb_integration_tests
```

## RAG eval report (for AI agent rating)

Each search case prints a `=== RAG_EVAL ... ===` block containing the **query**, filters, what was expected, and the ranked **hits with scores, source/line citations, and chunk content**. The same report is written to:

- `build/tests/integration/rag_eval_report.txt`

An AI agent can read that file and rate whether the retrieved chunks are relevant, well-ranked, and properly cited for the query.

## Container lifecycle

`integration_test.cpp` brings services up with `docker compose -f tests/integration/docker-compose.yml up -d --wait --remove-orphans` in `SetUpTestSuite()` and tears them down with `docker compose ... down -v --remove-orphans` in `TearDownTestSuite()`, so containers are removed automatically when the tests finish (pass or fail).

## Configuration (env)

- `KB_IT_EMBED_MODEL` (default `BAAI/bge-small-en-v1.5`) - model served by TEI
- `KB_IT_QDRANT_PORT` (default `16333`) / `KB_IT_EMBED_PORT` (default `18080`) - host ports
