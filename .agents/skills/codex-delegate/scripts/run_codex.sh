#!/usr/bin/env bash
set -euo pipefail

usage() {
    cat <<'EOF'
Usage:
  run_codex.sh <implement|resume|audit|review> [options] [-- <prompt|->]

Options:
  --repo <dir>       Repository root (default: current git root or PWD)
  --effort <level>   Reasoning effort: low | medium | high | xhigh
                     (defaults: medium for implement/resume, high for audit/review)
  --model <slug>     Override Codex model (default from ~/.codex/config.toml)
  --worktree         Run implement/resume in a new Codex-managed Git worktree
  --base <branch>    For review mode: diff against <branch> instead of --uncommitted
  --                 Separator before prompt text (use '-' to read prompt from stdin)
EOF
}

if [[ $# -lt 1 ]]; then
    usage >&2
    exit 2
fi

mode="$1"
shift

case "$mode" in
    implement|resume|audit|review) ;;
    -h|--help)
        usage
        exit 0
        ;;
    *)
        echo "[codex-delegate] unknown mode: $mode" >&2
        usage >&2
        exit 2
        ;;
esac

repo="$(git rev-parse --show-toplevel 2>/dev/null || pwd)"
effort=""
model=""
use_worktree=0
base_branch=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --repo)
            repo="$2"
            shift 2
            ;;
        --effort)
            effort="$2"
            shift 2
            ;;
        --model)
            model="$2"
            shift 2
            ;;
        --worktree)
            use_worktree=1
            shift
            ;;
        --base)
            base_branch="$2"
            shift 2
            ;;
        --)
            shift
            break
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            break
            ;;
    esac
done

if [[ -z "$effort" ]]; then
    case "$mode" in
        implement|resume) effort="medium" ;;
        audit|review) effort="high" ;;
    esac
fi

prompt=""
if [[ $# -gt 0 ]]; then
    if [[ "$1" == "-" ]]; then
        prompt="$(cat)"
    else
        prompt="$*"
    fi
fi

if [[ "$mode" != "review" && -z "$prompt" ]]; then
    echo "[codex-delegate] error: prompt required for mode '$mode'" >&2
    exit 2
fi

ts="$(date +%Y%m%d-%H%M%S)-$$"
log_file="/tmp/codex-delegate-${mode}-${ts}.log"
summary_file="/tmp/codex-delegate-${mode}-${ts}.last.md"
touch "$summary_file"

cd "$repo"

cmd=(codex exec)
case "$mode" in
    implement)
        cmd+=(-C "$repo" --approve-for-me --color never)
        [[ "$use_worktree" -eq 1 ]] && cmd+=(--worktree)
        ;;
    resume)
        cmd+=(resume --last)
        [[ "$use_worktree" -eq 1 ]] && cmd+=(--worktree)
        ;;
    audit)
        cmd+=(-C "$repo" -s read-only --ephemeral --color never)
        ;;
    review)
        cmd+=(review --ephemeral)
        if [[ -n "$base_branch" ]]; then
            cmd+=(--base "$base_branch")
        else
            cmd+=(--uncommitted)
        fi
        ;;
esac

cmd+=(-c "model_reasoning_effort=\"${effort}\"" -o "$summary_file")
if [[ -n "$model" ]]; then
    cmd+=(-m "$model")
fi
if [[ -n "$prompt" ]]; then
    cmd+=("$prompt")
fi

set +e
"${cmd[@]}" >"$log_file" 2>&1
rc=$?
set -e

echo "[codex-delegate] mode=$mode effort=$effort exit=$rc log=$log_file"
echo "=== CODEX SUMMARY ==="
if [[ -s "$summary_file" ]]; then
    cat "$summary_file"
else
    tail -n 40 "$log_file" || true
fi

rm -f "$summary_file"

if [[ "$mode" == "implement" || "$mode" == "resume" ]]; then
    echo ""
    echo "=== GIT STATUS ==="
    git -C "$repo" status --short
    echo ""
    echo "=== GIT DIFF STAT ==="
    git -C "$repo" diff --stat

    protected_prefixes=(
        "guest/abi/"
        "firmware/espressif/main/device/contracts/"
        "firmware/espressif/main/firmware_app.cpp"
        "firmware/espressif/main/runtime/bundlefs/"
        "firmware/espressif/main/platform/boards/esp32-p4-function-ev-board/"
        "firmware/espressif/components/"
    )
    while IFS= read -r status_line; do
        [[ -z "$status_line" ]] && continue
        rel_path="${status_line:3}"
        rel_path="${rel_path##* -> }"
        for prefix in "${protected_prefixes[@]}"; do
            if [[ "$rel_path" == "$prefix"* ]]; then
                echo "[PROTECTED-PATH-WARNING] modified protected path: $rel_path"
            fi
        done
    done < <(git -C "$repo" status --porcelain)
fi

exit "$rc"
