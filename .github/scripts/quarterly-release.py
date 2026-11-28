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


def list_prs(repo, state, base, *args):
    pages = json.loads(run(
        "gh", "api", "--method", "GET", f"repos/{repo}/pulls",
        "--paginate", "--slurp", "-F", "per_page=100", "-f", f"state={state}",
        "-f", f"base={base}", *args,
    ))
    return [pr for page in pages for pr in page]


def inline(text):
    # Keep PR titles and commit subjects from changing the Markdown structure.
    text = " ".join(text.splitlines())
    return re.sub(r"([\\\x60*_\[\]<>|])", r"\\\1", text)


def release_notes(repo, server, branch, base, snapshot):
    change_range = f"{base}..{snapshot}"
    incoming = set(git("rev-list", change_range).splitlines())
    included_prs = sorted(
        (pr for pr in list_prs(repo, "closed", "dev")
         if pr["merged_at"] and pr["merge_commit_sha"] in incoming),
        key=lambda pr: pr["number"],
    )
    sections = [
        f"Promote the reviewed `dev` snapshot `{snapshot}` to `master`.",
        f"[Full comparison]({server}/{repo}/compare/{base}...{snapshot})"
        f" · {len(incoming)} incoming commits.",
        "### Merged pull requests on dev",
        "\n".join(f"- #{pr['number']} {inline(pr['title'])}" for pr in included_prs)
        or "No merged PRs in this range. See the commit summary below.",
        "### Recent first-parent changes",
    ]
    pr_commits = {pr["merge_commit_sha"] for pr in included_prs}
    history = git("log", "--first-parent", "--format=%H%x09%s", change_range).splitlines()
    changes = []
    for line in history:
        sha, _, subject = line.partition("\t")
        if sha not in pr_commits:
            changes.append(f"- `{sha[:12]}` {inline(subject)}")
    sections.append("\n".join(changes[:20]) or "All first-parent changes are listed above.")
    if len(changes) > 20:
        sections.append(f"{len(changes) - 20} more entries in the full comparison.")
    sections.append(
        f"`{branch}` is a fixed snapshot. Review the release scope and CI, "
        "then use a merge commit to preserve the incoming history."
    )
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
