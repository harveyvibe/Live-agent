## Summary
-

## Changes
-

## Verification
- [ ] `powershell -ExecutionPolicy Bypass -File scripts\ci.ps1 -Preset windows-mingw-release` passed (all 6 stages)
- [ ] `clang-format --dry-run --Werror` clean on `src/` and `tests/`
- [ ] `templlm_core_tests` and `templlm_win32_tests` passed
- [ ] `LiveAgent.exe --version` and `LiveAgent.exe --smoke-test` verified
- [ ] No `build/`, `dist/`, `.env*`, or secret files staged
