# CI and quarterly releases

Pull requests into `dev` and `master`, and pushes to those branches, use the same
Windows/Linux CMake build and test workflow. Review feature changes on their PRs
into `dev`; review the release scope and CI on the PR into `master`.
The workflow runs the full suite first. If it fails, CTest reruns the failed
tests with verbose output for diagnosis, and the original failure still
blocks a passing check.

On January, April, July, and October 1 at 09:17 Asia/Shanghai, the quarterly
workflow snapshots `dev` and opens a PR from a `release/quarterly-YYYY-qN`
branch into `master`. The PR links the full comparison and lists merged `dev`
PRs and standalone first-parent commits together, newest first. Each entry
links to its PR or commit. PRs are ordered by merge time, standalone commits
by commit time, and dates are displayed in Asia/Shanghai. Commits covered by
a listed PR aren't repeated. Changes merged after the snapshot wait for the
next promotion.
There is no automatic merge, tag, or release.

The workflow skips a quarter if there are no changes, or if its PR already
exists. If an earlier quarterly PR is still open, finish it first, then use
**Actions → Quarterly release PR → Run workflow** on `master` to retry in the
current quarter. Merge a reviewed release PR with **Create a merge commit** to
retain the incoming history.

The quarterly workflow must be installed on the default branch (`master`)
before it runs. Under **Settings → Actions → General → Workflow permissions**,
enable **Allow GitHub Actions to create and approve pull requests** so the
workflow can open the PR with its repository token. For the resulting PR, a
maintainer selects **Approve workflows to run** to start its CI. GitHub can
disable scheduled workflows in inactive public repositories; re-enable this
workflow in Actions if that happens.
