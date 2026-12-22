#!/usr/bin/env bash
# One-command reproduction: build -> correctness -> benchmarks (if data present)
# -> analysis/plots/tables -> LaTeX PDFs. Log is captured by caller:
#   ./scripts/reproduce.sh 2>&1 | tee artifacts/proofs/reproduce_run.log
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT="$(pwd)"
echo "== epsdelta reproduce =="
echo "date: $(date -Is)"
echo "git: $(git rev-parse HEAD 2>/dev/null || echo nogit) branch=$(git branch --show-current 2>/dev/null || echo -)"
echo "host: $(uname -n)"

mkdir -p artifacts/proofs build results paper/figures paper/tables

echo "== machine info =="
{
  echo "date: $(date -Is)"
  echo "--- lscpu ---"; lscpu || true
  echo "--- free ---"; free -h || true
  echo "--- uname ---"; uname -a || true
  echo "--- os-release ---"; cat /etc/os-release || true
  echo "--- g++ ---"; g++ --version || true
  echo "--- cmake ---"; cmake --version || true
  echo "--- python ---"; python3 --version || true
  echo "--- uv ---"; uv --version || true
  echo "--- latex ---"; pdflatex --version 2>&1 | head -2 || echo "pdflatex missing"
  echo "--- git HEAD ---"; git rev-parse HEAD 2>/dev/null || true
  echo "--- git status ---"; git status --short || true
  echo "--- compiler flags: -O3 -DNDEBUG -std=c++20 (Release) ---"
  grep -R "GIT_TAG\|FetchContent_Declare" CMakeLists.txt 2>/dev/null || true
} | tee artifacts/proofs/machine_info.txt

echo "== configure & build (Release, -O3 -DNDEBUG) =="
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"

echo "== correctness suite =="
if ls data/raw/*.bin >/dev/null 2>&1; then
  ./build/epsdelta_correctness data/raw/*.bin 2>&1 | tee artifacts/proofs/correctness_test.log
else
  ./build/epsdelta_correctness 2>&1 | tee artifacts/proofs/correctness_test.log
fi
grep -q "PASS" artifacts/proofs/correctness_test.log

echo "== benchmarks =="
if [ -x scripts/run_benchmarks.sh ]; then
  bash scripts/run_benchmarks.sh --fresh 2>&1 | tee -a artifacts/proofs/reproduce_run.log || true
else
  echo "scripts/run_benchmarks.sh not present; skipping (no data)"
fi
if [ -f results/benchmarks.csv ] || ls results/*.csv >/dev/null 2>&1; then
  echo "benchmark CSVs present in results/"
else
  echo "WARNING: no benchmark CSVs in results/ - paper tables will be empty until benchmarks run"
fi

# Phase 2 tail-latency experiment: per-query sampling with an oracle gate.
# One dataset per harness invocation (bounds RAM); log captured as a proof.
echo "== tail latency (Phase 2) =="
if [ -x scripts/run_tail.sh ]; then
  bash scripts/run_tail.sh --fresh 2>&1 | tee artifacts/proofs/tail_run.log || true
else
  echo "scripts/run_tail.sh not present; skipping tail run"
fi

echo "== python analysis =="
if [ -f pyproject.toml ]; then
  uv sync
  uv run python scripts/analyze.py
  # tail_stats.py reads the raw tail CSV/metadata and writes the tail summary,
  # proof, figure, and table; must run BEFORE fill_macros.py (reads the summary).
  uv run python scripts/tail_stats.py
fi

# Order matters: analyze.py (summary/wilcoxon/case studies) and tail_stats.py
# (tail summary) must run BEFORE fill_macros.py (which reads those outputs);
# all before the LaTeX build.
echo "== fill paper macros =="
if [ -f pyproject.toml ]; then
  uv run python scripts/fill_macros.py || true
fi

echo "== latex =="
compile_tex() { # $1=dir $2=file.tex
  local d="$1" f="$2"
  [ -f "$d/$f" ] || return 0
  echo "-- compiling $d/$f --"
  if command -v latexmk >/dev/null 2>&1; then
    (cd "$d" && latexmk -pdf -interaction=nonstopmode "$f") || true
  else
    (cd "$d" && pdflatex -interaction=nonstopmode "$f" >/dev/null 2>&1 || true; \
       bibtex "${f%.tex}" >/dev/null 2>&1 || true; \
       pdflatex -interaction=nonstopmode "$f" >/dev/null 2>&1 || true; \
       pdflatex -interaction=nonstopmode "$f") || true
  fi
}
if command -v pdflatex >/dev/null 2>&1; then
  compile_tex docs proposal.tex
  compile_tex docs progress_report.tex
  compile_tex paper main.tex
  compile_tex slides presentation.tex
  echo "--- undefined reference check ---"
  grep -R "undefined" docs/*.log paper/*.log slides/*.log 2>/dev/null || echo "no undefined references in logs"
  for p in docs/proposal.pdf docs/progress_report.pdf paper/main.pdf slides/presentation.pdf; do
    [ -f "$p" ] && echo "$p: $(pdfinfo "$p" 2>/dev/null | grep Pages || echo '? pages')"
  done
else
  echo "pdflatex missing - skipping PDF build (install texlive via pacman)"
fi

echo "== reproduce complete =="
ls -lh artifacts/proofs/ results/ paper/figures/ 2>/dev/null || true
