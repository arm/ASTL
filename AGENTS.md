<!--
SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>

SPDX-License-Identifier: Apache-2.0
-->

# Repository Guidelines

## Project Structure & Module Organization

Core library code lives in `src/` with public headers under `include/astl/`. Platform and metric definitions are stored in `config/`. Native tests are grouped in `tests/unit_test/`, `tests/wrapper_test/`, `tests/e2e_test/`, and `tests/libsensors_collector_test/`. Language bindings live in `python/astl/` and `Go/astl/`; samples are in `samples/`, `python/samples/`, and `Go/examples/`. Tooling and automation scripts are in `scripts/` and `tools/`.

## Build, Test, and Development Commands

Use CMake presets for native development:

```sh
cmake -S . --preset debug
cmake --build --preset debug
ctest --preset debug
```

Use `just` for the common full-stack workflows:

```sh
just build debug      # configure + build with Ninja
just test debug       # C++, Python, and Go tests
just python-pytest    # pytest + mypy for python/
just go-test debug    # Go smoke tests against build/debug/lib
just format           # apply clang-format
just lint debug       # proto generation + clang-tidy lint
```

## Coding Style & Naming Conventions

C and C++ formatting is enforced by `.clang-format`: 2-space indentation, 120-column limit, left-aligned pointers, and attached braces. Run `just format` before submitting C/C++ changes. Keep public API headers in `include/astl/` and implementation details in `src/impl/`. Python code targets Python 3.10+ and is type-checked with `mypy`; keep pytest files as `test_*.py`. Go tests should follow the usual `*_test.go` convention already used in `Go/astl/`.

## C++ Compatibility

ASTL defaults to C++23 and must also build as C++20. Use the expected and optional types from
`utils/astl_cxx_compat.hpp`, including `astl::compat::optional` for `.transform()` operations. Do not directly include
`<expected>` or `<optional>` outside the compatibility implementation. Additional C++23-only headers or APIs require
a tested C++20 fallback. Validate compatibility changes in both `debug-cxx20` and `debug` configurations. Use
`utils/astl_json.hpp` when serializing compatibility optional values.

## Testing Guidelines

Prefer targeted runs while iterating, then finish with `just test debug`. Native tests are driven by CTest; Python discovery is defined in `python/pytest.ini` with `testpaths = tests` and `python_files = test_*.py`. Existing C++ test names use suffixes such as `_utests.cpp` and descriptive wrapper test files like `summary_api_tests.cpp`. Add regression coverage alongside the affected layer. `tests/unit_test/` tests are made for increasing code coverage and use trompeloeil to mock interfaces. `tests/wrapper_test/` tests are made to exercise the wrapper layer mostly in `src/astl_telemetry.cpp` that converts the C API into calls on the statically linked C++ library. `tests/e2e_test/` are end-to-end tests meant to sense-check the user experience.

## Commit & Pull Request Guidelines

Recent history uses concise, imperative subjects with issue tags, for example `[ASTL-314] Add read-immediate collection support` or `[NO-JIRA] Add pre-commit hook to auto-format code`. Follow that format and keep unrelated changes out of the same commit.

- Check open PRs for feature overlap during planning and again before submitting a PR. Inspect relevant diffs.
  Reuse or build on work under review wherever possible to avoid duplicate implementations.
- Start large changes with a design review PR before implementation. For example, use
  `doc/design/workload/README.md` for a proposal about workload-aware metrics. Typically, link a Jira ticket that
  identifies the requirements, scope, and impact on users. Aim for roughly 80% adherence to ASD-STE100
  (Simplified Technical English) in the design document. Use short sentences and consistent terms.
- Keep each PR focused and easy to review. Treat 2,500 changed lines (additions plus deletions) as a flexible
  threshold. Look for ways to divide large changes into GitHub stacked PRs. Give each PR one reviewable change
  and base each dependent PR on the branch it builds on.
- Each PR's commits are squashed into one commit when it merges into `main`. Write meaningful commit messages
  during development to help reviewers. Summarize the full PR in the squash commit message, which is the message
  preserved on `main`. To preserve individual changes as separate commits on `main`, use a GitHub stack with
  one PR per change.

When opening a PR, use `.github/PULL_REQUEST_TEMPLATE.md` and complete all applicable sections. In particular, select exactly one option under **Public API declaration** so the API and user-flow impact is explicit. Describe the behavior change and list validation performed (`ctest`, `just python-pytest`, `just go-test debug`, etc.). Include logs or screenshots only when they clarify docs, tooling, or user-facing output.

AI agents must never tick the PR template checkbox "I have performed a self-review of my own code". Leave it unchecked for a human to complete.

If the work implements a specific Jira ticket, reference its key in the PR title (for example, `[ASTL-123]`) and add a comment to the Jira ticket linking to the newly created PR. For work without a Jira ticket, include `[NO-JIRA]` in the PR title and explain the rationale in the PR description.

## Configuration Tips

ASTL resolves runtime configuration from `ASTL_CONFIG_DIR`; SCMI development can also override the telemetry mount with `ASTL_SCMI_SYSFS_TELEMETRY_ROOT`. Do not hardcode local paths in tests or samples.

## Documentation changes

If you update a .md file that has a matching .pdf, be sure to update the pdf file as well. Example:

```sh
pandoc doc/ASTL_API_specification.md \
  -o doc/ASTL_API_specification.pdf \
  --pdf-engine=pdflatex
```
