#!/usr/bin/env python3
"""
Find a successful FULL ci.yml workflow run whose checked-out git tree SHA
(`git rev-parse <sha>^{tree}`) matches the target commit.

Used by:
- `.github/workflows/ci.yml` on `push` to `main` so merging an up-to-date PR
  that just passed the full suite does not test the exact same tree twice.
- `.github/workflows/release.yml` `ci-gate` so a tag/dry-run accepts either an
  exact-commit full run or a same-tree full run with non-expired
  `rfc2217-interop-summary` artifact.

Stdlib-only and Python 3.9+ compatible.
"""
from __future__ import annotations

import argparse
import json
import re
import subprocess
from pathlib import Path
from typing import Callable

RECORDED_TREE_RE = re.compile(r"\[tree=([0-9a-f]{40})\]")
PR_EVENTS = frozenset({"pull_request", "pull_request_target"})


def extract_recorded_trees(jobs: list[dict]) -> set[str]:
    trees: set[str] = set()
    for j in jobs:
        if j.get("conclusion") != "success":
            continue
        for m in RECORDED_TREE_RE.finditer(str(j.get("name") or "")):
            trees.add(m.group(1))
    return trees


REQUIRED_FULL_JOB_PREFIXES = (
    "CI Gate",
    "Windows x64 (Modern)",
    "Windows x86 (Modern 32-bit)",
    "Windows x64 (Targeted for Win7 PE 6.01 Static /MT)",
    "Linux GCC (.so ABI v1 + ser2net V3 Interop)",
    "Linux Clang (ASan + Fatal UBSan + 60s Wire Fuzz)",
    "macOS Clang (.dylib ABI v1)",
    "Linux SDK Loader + ser2net 27/27 Interop",
)

MIN_FULL_JOBS = 8


def _gh_api_json(endpoint: str) -> dict:
    out = subprocess.check_output(["gh", "api", endpoint], text=True)
    return json.loads(out)


def _git_tree_sha_local(commit_sha: str) -> str:
    p = subprocess.run(
        ["git", "rev-parse", f"{commit_sha}^{{tree}}"],
        capture_output=True,
        text=True,
    )
    if p.returncode == 0:
        return p.stdout.strip()
    return ""


def _resolve_tree_sha(repo: str, commit_sha: str) -> str:
    local = _git_tree_sha_local(commit_sha)
    if local:
        return local
    try:
        data = _gh_api_json(f"repos/{repo}/commits/{commit_sha}")
        commit_obj = data.get("commit") or {}
        return str(
            (commit_obj.get("tree") or {}).get("sha")
            or (data.get("tree") or {}).get("sha")
            or ""
        )
    except Exception:
        return ""


def _jobs_satisfy_full_suite(jobs: list[dict]) -> bool:
    if len(jobs) < MIN_FULL_JOBS:
        return False
    # Zero skipped, failed, cancelled, or incomplete jobs allowed in a full-suite match.
    for j in jobs:
        if j.get("conclusion") != "success":
            return False
    names = [str(j.get("name") or "") for j in jobs]
    for req in REQUIRED_FULL_JOB_PREFIXES:
        if not any(req in nm for nm in names):
            return False
    return True


def _has_live_interop_artifact(artifacts: list[dict]) -> bool:
    for art in artifacts:
        if art.get("name") == "rfc2217-interop-summary" and not art.get("expired", True):
            return True
    return False


def find_same_tree_run(
    repo: str,
    target_commit: str,
    *,
    workflow: str = "ci.yml",
    current_run_id: str = "",
    require_interop_artifact: bool = False,
    max_pages: int = 5,
    tree_fetcher: Callable[[str, str], str] = _resolve_tree_sha,
    exact_runs_fetcher: Callable[[str, str, str], list[dict]] | None = None,
    runs_fetcher: Callable[[str, str], list[dict]] | None = None,
    page_fetcher: Callable[[str, str, int], list[dict]] | None = None,
    jobs_fetcher: Callable[[str, int], list[dict]] | None = None,
    artifacts_fetcher: Callable[[str, int], list[dict]] | None = None,
) -> tuple[dict | None, str]:
    target_tree = tree_fetcher(repo, target_commit)
    if not target_tree:
        return None, ""

    if exact_runs_fetcher is None and runs_fetcher is None:
        exact_runs_fetcher = lambda r, wf, sha: list(
            _gh_api_json(
                f"repos/{r}/actions/workflows/{wf}/runs?head_sha={sha}&status=completed&per_page=30"
            ).get("workflow_runs", [])
        )
    if page_fetcher is None and runs_fetcher is None:
        page_fetcher = lambda r, wf, page: list(
            _gh_api_json(
                f"repos/{r}/actions/workflows/{wf}/runs?status=success&per_page=100&page={page}"
            ).get("workflow_runs", [])
        )
    if jobs_fetcher is None:
        jobs_fetcher = lambda r, rid: list(
            _gh_api_json(f"repos/{r}/actions/runs/{rid}/jobs?per_page=100").get("jobs", [])
        )
    if artifacts_fetcher is None:
        artifacts_fetcher = lambda r, rid: list(
            _gh_api_json(f"repos/{r}/actions/runs/{rid}/artifacts?per_page=50").get("artifacts", [])
        )

    tree_cache: dict[str, str] = {target_commit: target_tree}
    seen_ids: set[str] = set()

    def _check_runs(batch: list[dict]) -> dict | None:
        for run in batch:
            rid = str(run.get("id") or "")
            if not rid or rid in seen_ids or (current_run_id and rid == str(current_run_id)):
                continue
            seen_ids.add(rid)
            if run.get("conclusion") != "success":
                continue
            head_sha = str(run.get("head_sha") or "")
            if not head_sha:
                continue
            event = str(run.get("event") or "")
            if event in PR_EVENTS:
                # A fork may edit ci.yml and name its jobs as it likes, so only this repository's branches count.
                if str((run.get("head_repository") or {}).get("full_name") or "").lower() != repo.lower():
                    continue
                jobs = jobs_fetcher(repo, int(rid))
                recorded = extract_recorded_trees(jobs)
                if recorded != {target_tree}:
                    continue
                if not _jobs_satisfy_full_suite(jobs):
                    continue
            else:
                if head_sha not in tree_cache:
                    tree_cache[head_sha] = tree_fetcher(repo, head_sha)
                if tree_cache[head_sha] != target_tree:
                    continue
                jobs = jobs_fetcher(repo, int(rid))
                recorded = extract_recorded_trees(jobs)
                if recorded and recorded != {target_tree}:
                    continue
                if not _jobs_satisfy_full_suite(jobs):
                    continue
            if require_interop_artifact:
                arts = artifacts_fetcher(repo, int(rid))
                if not _has_live_interop_artifact(arts):
                    continue
            return {
                "id": rid,
                "head_sha": head_sha,
                "html_url": str(run.get("html_url") or ""),
                "tree_sha": target_tree,
                "job_count": len(jobs),
                "event": event,
            }
        return None

    if exact_runs_fetcher is not None:
        exact_runs = exact_runs_fetcher(repo, workflow, target_commit)
        # The run on the commit itself that started last decides: an older or same-tree success does not hide its
        # failure. A re-run keeps its ID and gets a new start time.
        own_runs = [
            r
            for r in exact_runs
            if str(r.get("event") or "") not in PR_EVENTS and str(r.get("id") or "") != str(current_run_id)
        ]
        latest = max(own_runs, key=lambda r: (str(r.get("run_started_at") or ""), int(r["id"])), default=None)
        if latest is not None and latest.get("conclusion") != "success":
            return None, target_tree
        found = _check_runs(exact_runs)
        if found is not None:
            return found, target_tree

    if runs_fetcher is not None:
        found = _check_runs(runs_fetcher(repo, workflow))
        return found, target_tree

    if page_fetcher is not None:
        for page in range(1, max_pages + 1):
            batch = page_fetcher(repo, workflow, page)
            if not batch:
                break
            found = _check_runs(batch)
            if found is not None:
                return found, target_tree
            if len(batch) < 100:
                break

    return None, target_tree


def _write_github_output(path: Path, values: dict[str, str]) -> None:
    with path.open("a", encoding="utf-8", newline="\n") as f:
        for k, v in values.items():
            f.write(f"{k}={v}\n")


def run_self_test() -> int:
    t_aaa = "a" * 40
    t_bbb = "b" * 40
    t_head = "1" * 40
    t_merge = "2" * 40

    full_jobs = [
        {"name": "CI Gate (Docs-Only & Same-Tree Check)", "conclusion": "success"},
        {"name": "Windows x64 (Modern)", "conclusion": "success"},
        {"name": "Windows x86 (Modern 32-bit)", "conclusion": "success"},
        {"name": "Windows x64 (Targeted for Win7 PE 6.01 Static /MT)", "conclusion": "success"},
        {"name": "Linux GCC (.so ABI v1 + ser2net V3 Interop)", "conclusion": "success"},
        {"name": "Linux Clang (ASan + Fatal UBSan + 60s Wire Fuzz)", "conclusion": "success"},
        {"name": "macOS Clang (.dylib ABI v1)", "conclusion": "success"},
        {"name": f"Linux SDK Loader + ser2net 27/27 Interop (v0.1.2 & pinned headers) [tree={t_aaa}]", "conclusion": "success"},
    ]
    draft_jobs = [
        {"name": "CI Gate (Docs-Only & Same-Tree Check)", "conclusion": "success"},
        {"name": "Windows x64 (Modern)", "conclusion": "success"},
        {"name": "Windows x86 (Modern 32-bit)", "conclusion": "skipped"},
        {"name": "Windows x64 (Targeted for Win7 PE 6.01 Static /MT)", "conclusion": "skipped"},
        {"name": "Linux GCC (.so ABI v1 + ser2net V3 Interop)", "conclusion": "success"},
        {"name": "Linux Clang (ASan + Fatal UBSan + 60s Wire Fuzz)", "conclusion": "skipped"},
        {"name": "macOS Clang (.dylib ABI v1)", "conclusion": "skipped"},
        {"name": f"Linux SDK Loader + ser2net 27/27 Interop (v0.1.2 & pinned headers) [tree={t_aaa}]", "conclusion": "success"},
    ]
    skipped_full = [dict(j) for j in full_jobs]
    skipped_full[6]["conclusion"] = "skipped"
    missing_job_full = [dict(j, name="Another job") if "macOS" in j["name"] else dict(j) for j in full_jobs]

    trees = {
        "main_sha": t_aaa,
        "pr_full_sha": t_aaa,
        "pr_draft_sha": t_aaa,
        "other_tree_sha": t_bbb,
        "expired_art_sha": t_aaa,
        "current_sha": t_aaa,
    }
    tf = lambda _r, sha: trees.get(sha, "")
    af_live = lambda _r, _rid: [{"name": "rfc2217-interop-summary", "expired": False}]
    af_expired = lambda _r, _rid: [{"name": "rfc2217-interop-summary", "expired": True}]
    af_empty = lambda _r, _rid: []

    # 1. Same tree + all required jobs green + live interop artifact -> found
    m, t = find_same_tree_run(
        "o/r",
        "main_sha",
        current_run_id="999",
        require_interop_artifact=True,
        tree_fetcher=tf,
        runs_fetcher=lambda _r, _w: [{"id": 101, "conclusion": "success", "head_sha": "pr_full_sha", "html_url": "https://example/101"}],
        jobs_fetcher=lambda _r, _id: full_jobs,
        artifacts_fetcher=af_live,
    )
    assert m is not None and m["id"] == "101" and t == t_aaa, (m, t)

    # 2. Same tree + draft, skipped, or missing required job -> rejected
    for label, bad_jobs in (
        ("draft", draft_jobs),
        ("skipped_one", skipped_full),
        ("missing_macos", missing_job_full),
    ):
        m2, _ = find_same_tree_run(
            "o/r",
            "main_sha",
            require_interop_artifact=False,
            tree_fetcher=tf,
            runs_fetcher=lambda _r, _w: [{"id": 102, "conclusion": "success", "head_sha": "pr_draft_sha", "html_url": "https://example/102"}],
            jobs_fetcher=lambda _r, _id, bj=bad_jobs: bj,
            artifacts_fetcher=af_live,
        )
        assert m2 is None, f"Expected {label} run to be rejected, got {m2}"

    # 3. Expired or missing interop artifact when required -> rejected
    for label, af in (("expired", af_expired), ("missing", af_empty)):
        m3, _ = find_same_tree_run(
            "o/r",
            "main_sha",
            require_interop_artifact=True,
            tree_fetcher=tf,
            runs_fetcher=lambda _r, _w: [{"id": 103, "conclusion": "success", "head_sha": "expired_art_sha", "html_url": "https://example/103"}],
            jobs_fetcher=lambda _r, _id: full_jobs,
            artifacts_fetcher=af,
        )
        assert m3 is None, f"Expected {label} interop artifact to be rejected, got {m3}"

    # 4. Different tree + full jobs -> rejected
    m4, _ = find_same_tree_run(
        "o/r",
        "main_sha",
        require_interop_artifact=True,
        tree_fetcher=tf,
        runs_fetcher=lambda _r, _w: [{"id": 104, "conclusion": "success", "head_sha": "other_tree_sha", "html_url": "https://example/104"}],
        jobs_fetcher=lambda _r, _id: full_jobs,
        artifacts_fetcher=af_live,
    )
    assert m4 is None, f"Expected different tree run to be rejected, got {m4}"

    # 5. current_run_id excluded
    m5, _ = find_same_tree_run(
        "o/r",
        "main_sha",
        current_run_id="105",
        require_interop_artifact=True,
        tree_fetcher=tf,
        runs_fetcher=lambda _r, _w: [{"id": 105, "conclusion": "success", "head_sha": "current_sha", "html_url": "https://example/105"}],
        jobs_fetcher=lambda _r, _id: full_jobs,
        artifacts_fetcher=af_live,
    )
    assert m5 is None, f"Expected current_run_id to be skipped, got {m5}"

    # 6. PR run verified strictly by [tree=<40-hex>] tag
    pr_trees = {"pr_behind": t_head, "main_merge": t_merge}
    pr_tf = lambda _r, sha: pr_trees.get(sha, "")
    pr_merge_jobs = [
        dict(j, name=f"Linux SDK Loader + ser2net 27/27 Interop (v0.1.2 & pinned headers) [tree={t_merge}]")
        if "Linux SDK Loader" in j["name"]
        else dict(j)
        for j in full_jobs
    ]
    pr_behind_run = {
        "id": 701, "event": "pull_request", "conclusion": "success",
        "head_sha": "pr_behind", "html_url": "https://example/701",
        "head_repository": {"full_name": "o/r"},
    }
    m6_ok, _ = find_same_tree_run(
        "o/r", "main_merge",
        require_interop_artifact=True,
        tree_fetcher=pr_tf,
        runs_fetcher=lambda _r, _w: [pr_behind_run],
        jobs_fetcher=lambda _r, _id: pr_merge_jobs,
        artifacts_fetcher=af_live,
    )
    assert m6_ok is not None and m6_ok["id"] == "701" and m6_ok["event"] == "pull_request", m6_ok
    m6_bad, _ = find_same_tree_run(
        "o/r", "pr_behind",
        require_interop_artifact=True,
        tree_fetcher=pr_tf,
        exact_runs_fetcher=lambda _r, _w, _s: [pr_behind_run],
        page_fetcher=lambda _r, _w, _p: [],
        jobs_fetcher=lambda _r, _id: pr_merge_jobs,
        artifacts_fetcher=af_live,
    )
    assert m6_bad is None, f"Expected behind-base PR run rejected for PR head, got {m6_bad}"

    # 7. PR run with NO [tree=...] tag rejected even when head tree matches
    pr_untagged_jobs = [
        dict(j, name="Linux SDK Loader + ser2net 27/27 Interop (v0.1.2 & pinned headers)")
        if "Linux SDK Loader" in j["name"]
        else dict(j)
        for j in full_jobs
    ]
    pr_untagged_run = {
        "id": 702, "event": "pull_request", "conclusion": "success",
        "head_sha": "main_merge", "html_url": "https://example/702",
        "head_repository": {"full_name": "o/r"},
    }
    m7, _ = find_same_tree_run(
        "o/r", "main_merge",
        require_interop_artifact=True,
        tree_fetcher=pr_tf,
        runs_fetcher=lambda _r, _w: [pr_untagged_run],
        jobs_fetcher=lambda _r, _id: pr_untagged_jobs,
        artifacts_fetcher=af_live,
    )
    assert m7 is None, f"Expected untagged PR run rejected, got {m7}"

    # 8. PR run where [tree=...] appears ONLY on skipped/failed job or conflicts -> rejected
    for bad_conc in ("skipped", "failure"):
        bad_tagged = list(pr_untagged_jobs) + [
            {"name": f"Extra [tree={t_merge}]", "conclusion": bad_conc}
        ]
        m8, _ = find_same_tree_run(
            "o/r", "main_merge",
            require_interop_artifact=False,
            tree_fetcher=pr_tf,
            runs_fetcher=lambda _r, _w: [pr_behind_run],
            jobs_fetcher=lambda _r, _id, bj=bad_tagged: bj,
            artifacts_fetcher=af_live,
        )
        assert m8 is None, f"Expected {bad_conc}-only tree tag rejected, got {m8}"

    conflict_jobs = [
        dict(j, name=f"Windows x64 (Modern) [tree={t_head}]")
        if "Windows x64 (Modern)" in j["name"]
        else dict(j)
        for j in pr_merge_jobs
    ]
    m9, _ = find_same_tree_run(
        "o/r", "main_merge",
        require_interop_artifact=False,
        tree_fetcher=pr_tf,
        runs_fetcher=lambda _r, _w: [pr_behind_run],
        jobs_fetcher=lambda _r, _id: conflict_jobs,
        artifacts_fetcher=af_live,
    )
    assert m9 is None, f"Expected conflicting tree tags rejected, got {m9}"

    # 9. A run of a fork's pull request is rejected, also when the fork has been deleted.
    for fork in ({"full_name": "stranger/r"}, None):
        m10, _ = find_same_tree_run(
            "o/r", "main_merge",
            require_interop_artifact=True,
            tree_fetcher=pr_tf,
            runs_fetcher=lambda _r, _w, fk=fork: [dict(pr_behind_run, head_repository=fk)],
            jobs_fetcher=lambda _r, _id: pr_merge_jobs,
            artifacts_fetcher=af_live,
        )
        assert m10 is None, f"Expected the run of fork {fork} to be rejected, got {m10}"

    # 11. The run on the commit itself that started last decides.
    def own(rid: int, conclusion: str, hour: int = 10) -> dict:
        return {
            "id": rid, "event": "push", "conclusion": conclusion, "head_sha": "main_sha", "html_url": "",
            "run_started_at": f"2026-01-01T{hour}:00:00Z",
        }

    for label, runs, expected in (
        ("later failure", [own(802, "failure"), own(801, "success")], None),
        ("later cancellation", [own(803, "cancelled"), own(801, "success")], None),
        ("later success", [own(804, "success"), own(802, "failure")], "804"),
        ("older run repeated later, green", [own(802, "failure"), own(801, "success", 11)], "801"),
        ("older run repeated later, red", [own(802, "success"), own(801, "failure", 11)], None),
        ("own failure, same tree elsewhere", [own(805, "failure")], None),
        ("no run on the commit, same tree elsewhere", [], "101"),
    ):
        m11, _ = find_same_tree_run(
            "o/r", "main_sha",
            require_interop_artifact=True,
            tree_fetcher=tf,
            exact_runs_fetcher=lambda _r, _w, _s, rs=runs: rs,
            page_fetcher=lambda _r, _w, _p: [
                {"id": 101, "conclusion": "success", "head_sha": "pr_full_sha", "html_url": ""}
            ],
            jobs_fetcher=lambda _r, _id: full_jobs,
            artifacts_fetcher=af_live,
        )
        assert (m11 or {}).get("id") == expected, f"{label}: expected {expected}, got {m11}"

    print("FIND_SAME_TREE_CI_RUN_SELF_TEST_OK")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Find a successful full ci.yml run matching HEAD's git tree SHA.")
    ap.add_argument("--repo", help="GitHub owner/repo")
    ap.add_argument("--commit", default="HEAD", help="Target git commit SHA (default HEAD)")
    ap.add_argument("--workflow", default="ci.yml", help="Workflow filename (default ci.yml)")
    ap.add_argument("--current-run-id", default="", help="Exclude this run ID from matching")
    ap.add_argument("--require-interop-artifact", action="store_true", help="Require non-expired rfc2217-interop-summary artifact")
    ap.add_argument("--github-output", default="", help="Optional path to append key=value outputs")
    ap.add_argument("--self-test", action="store_true", help="Run offline self-tests")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()
    if not args.repo:
        ap.error("--repo is required unless --self-test is passed")

    match, tree_sha = find_same_tree_run(
        args.repo,
        args.commit,
        workflow=args.workflow,
        current_run_id=args.current_run_id,
        require_interop_artifact=args.require_interop_artifact,
    )
    if match:
        print(
            f"SAME_TREE_FULL_CI_RUN_ID={match['id']} tree={match['tree_sha']} "
            f"commit={match['head_sha']} jobs={match['job_count']} url={match['html_url']}"
        )
        if args.github_output:
            _write_github_output(
                Path(args.github_output),
                {
                    "found": "true",
                    "run_id": match["id"],
                    "run_url": match["html_url"],
                    "head_sha": match["head_sha"],
                    "tree_sha": match["tree_sha"],
                    "event": match["event"],
                },
            )
    else:
        print(f"SAME_TREE_FULL_CI_RUN_NONE tree={tree_sha}")
        if args.github_output:
            _write_github_output(
                Path(args.github_output),
                {
                    "found": "false",
                    "run_id": "",
                    "run_url": "",
                    "head_sha": "",
                    "tree_sha": tree_sha,
                    "event": "",
                },
            )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
