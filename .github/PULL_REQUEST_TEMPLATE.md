## Summary
-

## Changes
-

## Verification
- [ ] `powershell -ExecutionPolicy Bypass -File scripts\ci.ps1 -Preset windows-mingw-release` passed (all 6 stages)
- [ ] `clang-format --dry-run --Werror` clean on `src/` and `tests/`
- [ ] `snippet_core_tests` and `snippet_win32_tests` passed
- [ ] `snippet.exe --version` and `snippet.exe --smoke-test` verified
- [ ] No `build/`, `dist/`, `.env*`, or secret files staged
