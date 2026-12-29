---
name: pr-workflow
description: End-to-end automated Git branch, Windows verification gate, and GitHub Pull Request workflow for LiveAgent C++20 on Windows (PowerShell 5.1 + gh CLI + scripts/open-pr.ps1). Use whenever finishing code changes, opening a PR, or running parallel isolated tasks.
---

# Automated GitHub PR Workflow (LiveAgent C++20 — Windows Only)

> **Core rule:** Never commit or push directly to `main` or `master`. Every task follows:
> **isolated branch/worktree -> `scripts\ci.ps1` green Verification Gate -> atomic commit -> GitHub Pull Request -> Windows CI checks.**

---

## 1. Before Editing — Ensure Branch Isolation

1. **Inspect current branch and working tree (PowerShell):**
   ```powershell
   git branch --show-current
   git status -s
   ```
2. **If already on a feature branch / T3 worktree:** Keep working there. Do not nest worktrees.
3. **If on `main` or `master`:** Create a focused branch before committing:
   ```powershell
   git checkout -b <type>/<short-slug>
   ```
   Allowed `<type>` prefixes (matched by `.github/workflows/auto-pr.yml`): `feat`, `fix`, `refactor`, `chore`, `docs`.
4. **Parallel tasks in T3 Code:** Use T3's native Worktree mode or `delegate_task` with `isolation: "worktree"`.

---

## 2. Before Committing — Verification Gate & Diff Hygiene

1. **Run the full 6-stage Windows CI runner:**
   ```powershell
   powershell -ExecutionPolicy Bypass -File scripts\ci.ps1 -Preset windows-mingw-release
   ```
   All 6 stages must exit `0`:
   - `clang-format --dry-run --Werror`
   - `VERSION` / 2 `prompts/*.md` / `CHANGELOG.md` check
   - CMake configure + Ninja build (`-Wall -Wextra -Wpedantic -Werror`)
   - CTest (`templlm_core_tests` + `templlm_win32_tests`)
   - Headless smoke checks (`LiveAgent.exe --version`, `LiveAgent.exe --smoke-test`)
   - Portable ZIP + `SHA256SUMS.txt` packaging
2. **Check diff hygiene:**
   - Never stage `build/`, `dist/`, `.env*`, `*.exe`, `*.zip`, `*.pdb`, `*.log`, or `*.tmp`.
   - Stage explicit file paths — never run `git add .` blindly.
   - Use Conventional Commits: `feat:`, `fix:`, `refactor:`, `chore:`, `docs:`.

---

## 3. Push & Open Pull Request Automatically

### Option A — Local one-command script (recommended)
```powershell
powershell -ExecutionPolicy Bypass -File scripts\open-pr.ps1
```
Supports `-Base <branch>`, `-Title "<title>"`, `-Preset windows-mingw-release`, `-SkipVerify`, and `-Draft`.

### Option B — Push feature branch to trigger GitHub Actions Auto-PR
```powershell
git push -u origin HEAD
```
Pushing any `feat/**`, `feature/**`, `fix/**`, `chore/**`, `refactor/**`, or `docs/**` branch triggers `.github/workflows/auto-pr.yml` on `windows-latest` (`pwsh`), opening a PR automatically if none exists yet.

> **GitHub repo setting required for Option B:**
> *Settings > Actions > General > Workflow permissions > Allow GitHub Actions to create and approve pull requests*.

### Monitor Windows CI checks
```powershell
gh pr checks
gh pr view --web
```
If running inside T3 Code and `link_pull_request` is available, link the full PR URL in the thread.

---

## 4. Handling Review Feedback & Conflicts (PowerShell)

- **Review updates:** Make fixes on the same PR branch, re-run `scripts\ci.ps1`, commit, and `git push`.
- **Rebase / merge conflicts:**
  ```powershell
  git fetch origin main
  git merge origin/main
  # Resolve conflicts -> re-run scripts\ci.ps1 -> commit & push
  ```
- **Cleanup:** Keep the branch/worktree until the PR is merged or closed.
