"""Open a PR for a fixed snapshot of dev without changing master."""

import json
import os
import re
import subprocess
from datetime import datetime
from zoneinfo import ZoneInfo


def run(*command, input=None):
    return subprocess.check_output(command, input=input, encoding="utf-8").strip()


def git(*args):
    return run("git", *args)


def api_list(endpoint, *args):
    pages = json.loads(run(
        "gh", "api", "--method", "GET", endpoint,
        "--paginate", "--slurp", "-F", "per_page=100", *args,
    ))
    return [item for page in pages for item in page]


def list_prs(repo, state, base, *args):
    return api_list(f"repos/{repo}/pulls", "-f", f"state={state}", "-f", f"base={base}", *args)


def inline(text):
    # Keep PR titles and commit subjects from changing the Markdown structure.
    text = " ".join(text.splitlines())
    return re.sub(r"([\\\x60*_\[\]<>|])", r"\\\1", text)


def pr_covered_commits(repo, history, included_prs):
    merge_points = {pr["merge_commit_sha"] for pr in included_prs}
    positions = {sha: i for i, (sha, *_) in enumerate(history)}
    covered = merge_points.copy()
    for pr in included_prs:
        i = positions.get(pr["merge_commit_sha"])
        if i is None or i + 1 == len(history) or len(history[i][1].split()) != 1:
            continue
        # Squash and rebase both look like single-parent commits. For a rebase,
        # only group the contiguous predecessors GitHub associates with this PR.
        number = pr["number"]
        details = json.loads(run("gh", "api", f"repos/{repo}/pulls/{number}"))
        for sha, parents, _, _ in history[i + 1:i + details["commits"]]:
            if sha in merge_points or len(parents.split()) != 1:
                break
            if not any(other["number"] == number
                       for other in api_list(f"repos/{repo}/commits/{sha}/pulls")):
                break
            covered.add(sha)
    return covered


def release_notes(repo, server, branch, base, snapshot):
    change_range = f"{base}..{snapshot}"
    incoming = set(git("rev-list", change_range).splitlines())
    included_prs = [pr for pr in list_prs(repo, "closed", "dev")
                    if pr["merged_at"] and pr["merge_commit_sha"] in incoming]
    history = [line.split("\0", 3) for line in git(
        "log", "--first-parent", "--format=%H%x00%P%x00%cI%x00%s", change_range,
    ).split("\n") if line]
    covered = pr_covered_commits(repo, history, included_prs)
    changes = []
    for pr in included_prs:
        number = pr["number"]
        changes.append((
            datetime.fromisoformat(pr["merged_at"].replace("Z", "+00:00")),
            f"PR [#{number}]({server}/{repo}/pull/{number}): {inline(pr['title'])}",
        ))
    for sha, _, date, subject in history:
        if sha not in covered:
            changes.append((
                datetime.fromisoformat(date),
                f"Commit [`{sha[:8]}`]({server}/{repo}/commit/{sha}): {inline(subject)}",
            ))
    changes.sort(key=lambda change: change[0], reverse=True)
    timezone = ZoneInfo("Asia/Shanghai")
    timeline = "\n".join(f"- {date.astimezone(timezone):%Y-%m-%d} — {change}"
                         for date, change in changes)
    sections = [
        "## Quarterly release: dev → master",
        f"Promotes the `dev` snapshot at `{snapshot}` to `master`.",
        f"[View the full diff]({server}/{repo}/compare/{base}...{snapshot})"
        f" · {len(incoming)} incoming commits.",
        "## Changes",
        timeline or "No changes in this snapshot.",
        f"`{branch}` is a fixed snapshot. Review the release scope and CI, "
        "then use a merge commit to preserve the incoming history.",
    ]
    return "\n\n".join(sections)


def main():
    repo = os.environ["GITHUB_REPOSITORY"]
    server = os.environ["GITHUB_SERVER_URL"]
    today = datetime.now(ZoneInfo("Asia/Shanghai")).date()
    # Name the promotion window, not the dates of commits included in it.
    window = f"{today.year}-Q{(today.month - 1) // 3 + 1}"
    prefix = "release/quarterly-"
    branch = prefix + window.lower()
    owner = repo.split("/", 1)[0]

    existing = list_prs(repo, "all", "master", "-f", f"head={owner}:{branch}")
    if existing:
        print(f"Release PR already exists for {window}: {existing[0]['html_url']}")
        return

    for pr in list_prs(repo, "open", "master"):
        head = pr["head"]
        if (head["repo"] or {}).get("full_name") == repo and head["ref"].startswith(prefix):
            print(f"Finish the open release PR before cutting another: {pr['html_url']}")
            return

    base = git("rev-parse", "refs/remotes/origin/master")
    # A retry after branch creation uses the same snapshot if PR creation failed.
    release_ref = f"refs/remotes/origin/{branch}"
    existing_snapshot = git("for-each-ref", "--format=%(objectname)", release_ref)
    snapshot = existing_snapshot or git("rev-parse", "refs/remotes/origin/dev")
    if not git("diff", "--name-only", "--no-renames", f"{base}...{snapshot}"):
        print("No changes to promote.")
        return

    body = release_notes(repo, server, branch, base, snapshot)
    if not existing_snapshot:
        dest = f"refs/heads/{branch}"
        git("push", f"--force-with-lease={dest}:", "origin", f"{snapshot}:{dest}")
    payload = {"base": "master", "head": branch,
               "title": f"Release {window}: promote dev to master", "body": body}
    pr = json.loads(run("gh", "api", "--method", "POST", f"repos/{repo}/pulls",
                        "--input", "-", input=json.dumps(payload)))
    print(pr["html_url"])


if __name__ == "__main__":
    main()
