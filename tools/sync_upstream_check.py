#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check upstream Xbox 360 plugin repositories against UPSTREAM_BASELINE.json."""

import argparse
import json
import os
import sys
import urllib.error
import urllib.request
from pathlib import Path
from typing import Any, Dict, List, Optional

API_ROOT = "https://api.github.com"
ISSUE_PREFIX = "[Upstream Sync]"
ISSUE_TITLE = "[Upstream Sync] Upstream plugin updates available"


def github_request(
    url: str,
    token: Optional[str] = None,
    method: str = "GET",
    payload: Optional[Dict[str, Any]] = None,
) -> Any:
    """Perform a JSON request against the GitHub REST API."""
    headers = {
        "Accept": "application/vnd.github+json",
        "User-Agent": "USB-Multi-Hub-X360-Upstream-Watcher/1.0",
        "X-GitHub-Api-Version": "2022-11-28",
    }
    if token:
        headers["Authorization"] = f"Bearer {token}"

    data = None
    if payload is not None:
        headers["Content-Type"] = "application/json; charset=utf-8"
        data = json.dumps(payload).encode("utf-8")

    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    with urllib.request.urlopen(req, timeout=15) as resp:
        raw = resp.read().decode("utf-8")
        return json.loads(raw) if raw else None


def fetch_latest_release_tag(repo: str, token: Optional[str]) -> Optional[str]:
    """Return latest published release tag for a repo, or None if none exists."""
    url = f"{API_ROOT}/repos/{repo}/releases/latest"
    try:
        rel = github_request(url, token=token)
        return rel.get("tag_name") if isinstance(rel, dict) else None
    except urllib.error.HTTPError as exc:
        if exc.code == 404:
            return None
        raise


def inspect_upstream(entry: Dict[str, Any], token: Optional[str]) -> Dict[str, Any]:
    """Compare live HEAD commit and release tag against a single baseline entry."""
    repo = entry["repo"]
    branch = entry["branch"]
    head_url = f"{API_ROOT}/repos/{repo}/commits/{branch}"
    head = github_request(head_url, token=token)

    live_sha = head["sha"]
    live_date = head["commit"]["committer"]["date"]
    live_msg = head["commit"]["message"].splitlines()[0].strip()
    live_release = fetch_latest_release_tag(repo, token=token)

    base_sha = entry["commit_sha"]
    base_release = entry.get("latest_release")
    commit_changed = live_sha != base_sha
    release_changed = (live_release is not None) and (live_release != base_release)

    compare_url = (
        f"https://github.com/{repo}/compare/{base_sha}...{live_sha}"
        if commit_changed
        else f"https://github.com/{repo}/commit/{live_sha}"
    )

    return {
        "name": entry["name"],
        "repo": repo,
        "branch": branch,
        "local_path": entry["local_path"],
        "baseline_sha": base_sha,
        "baseline_date": entry.get("commit_date"),
        "baseline_release": base_release,
        "live_sha": live_sha,
        "live_date": live_date,
        "live_message": live_msg,
        "live_release": live_release,
        "commit_changed": commit_changed,
        "release_changed": release_changed,
        "updated": commit_changed or release_changed,
        "compare_url": compare_url,
    }


def render_markdown_report(results: List[Dict[str, Any]]) -> str:
    """Format a Markdown status/sync report for updated upstream repositories."""
    updated = [r for r in results if r["updated"]]
    lines = [
        "## Upstream Plugin Sync Report",
        "",
        "| Module | Upstream Repo | Baseline | Latest | Local Target | Compare / Status |",
        "| :--- | :--- | :--- | :--- | :--- | :--- |",
    ]
    for r in results:
        base_rel = r["baseline_release"] or "-"
        live_rel = r["live_release"] or "-"
        base_str = f"`{r['baseline_sha'][:7]}` ({base_rel})"
        live_str = f"`{r['live_sha'][:7]}` ({live_rel})"
        if r["updated"]:
            status = f"[View Diff]({r['compare_url']})"
        else:
            status = "Up to date"
        lines.append(
            f"| **{r['name']}** | [`{r['repo']}`](https://github.com/{r['repo']}) "
            f"| {base_str} | {live_str} | `{r['local_path']}` | {status} |"
        )

    if updated:
        lines.extend(["", "### Changed Upstreams Details", ""])
        for r in updated:
            lines.append(f"- **{r['name']}** (`{r['repo']}` -> `{r['local_path']}`)")
            if r["commit_changed"]:
                lines.append(
                    f"  - New commit `{r['live_sha'][:10]}` ({r['live_date']}): {r['live_message']}"
                )
                lines.append(f"  - Diff: {r['compare_url']}")
            if r["release_changed"]:
                lines.append(
                    f"  - Release tag changed: `{r['baseline_release']}` -> `{r['live_release']}` "
                    f"(https://github.com/{r['repo']}/releases/tag/{r['live_release']})"
                )
        lines.extend(
            [
                "",
                "### Sync Checklist",
                "1. Review the upstream diff link(s) above against `src/secpatch`, `src/usbaudio`, `src/xadapter`, or `src/xboxinput`.",
                "2. Port relevant fixes into the corresponding module folder cleanly, keeping `UnifiedHooks` & `HubCoordinator` integration intact.",
                "3. Run host tests (`ctest`) and `./build.sh`, then update `UPSTREAM_BASELINE.json`.",
            ]
        )

    lines.append("")
    return "\n".join(lines)


def upsert_github_issue(repo_slug: str, token: str, body: str) -> str:
    """Create or update a single open [Upstream Sync] tracking issue."""
    list_url = f"{API_ROOT}/repos/{repo_slug}/issues?state=open&per_page=50"
    issues = github_request(list_url, token=token) or []
    existing = next(
        (
            it
            for it in issues
            if isinstance(it, dict)
            and "pull_request" not in it
            and str(it.get("title", "")).startswith(ISSUE_PREFIX)
        ),
        None,
    )

    if existing:
        number = existing["number"]
        patch_url = f"{API_ROOT}/repos/{repo_slug}/issues/{number}"
        github_request(
            patch_url,
            token=token,
            method="PATCH",
            payload={"title": ISSUE_TITLE, "body": body},
        )
        return f"UPDATED_ISSUE:#{number}"

    create_url = f"{API_ROOT}/repos/{repo_slug}/issues"
    created = github_request(
        create_url,
        token=token,
        method="POST",
        payload={"title": ISSUE_TITLE, "body": body},
    )
    return f"CREATED_ISSUE:#{created['number']}"


def main() -> int:
    default_baseline = Path(__file__).resolve().parent.parent / "UPSTREAM_BASELINE.json"
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--baseline", type=Path, default=default_baseline)
    ap.add_argument("--json-out", type=Path, default=None)
    ap.add_argument(
        "--simulate-drift",
        action="store_true",
        help="Mutate one baseline SHA in memory to verify Markdown report output.",
    )
    ap.add_argument(
        "--github-issue",
        action="store_true",
        help="Open or update an [Upstream Sync] GitHub issue when updates exist.",
    )
    args = ap.parse_args()

    cfg = json.loads(args.baseline.read_text(encoding="utf-8"))
    upstreams = cfg.get("upstreams", [])
    if args.simulate_drift and len(upstreams) > 1:
        # Simulate drift on a real repo (usb-audio-x360) without modifying the JSON file.
        upstreams = [dict(u) for u in upstreams]
        upstreams[1]["commit_sha"] = "0000000000000000000000000000000000000000"

    token = os.environ.get("GITHUB_TOKEN") or None
    results = [inspect_upstream(entry, token=token) for entry in upstreams]
    has_updates = any(r["updated"] for r in results)

    if args.json_out:
        args.json_out.write_text(
            json.dumps({"has_updates": has_updates, "results": results}, indent=2) + "\n",
            encoding="utf-8",
        )

    if not has_updates:
        print("ALL_UPSTREAMS_UP_TO_DATE")
        return 0

    report = render_markdown_report(results)
    print(report)

    if args.github_issue:
        repo_slug = os.environ.get("GITHUB_REPOSITORY")
        if token and repo_slug:
            action = upsert_github_issue(repo_slug, token, report)
            print(action)
        else:
            print("SKIPPED_ISSUE_SYNC (GITHUB_TOKEN or GITHUB_REPOSITORY not set)")

    return 0


if __name__ == "__main__":
    sys.exit(main())
