# Contributing

- **Results are the most useful contribution.** The CPU, memory and graphics
  scales need results from many machines, ideally with `winsat formal` run on
  the same hardware. Open an issue with the "Benchmark result" template.
- Code follows the
  [Linux kernel coding style](https://docs.kernel.org/process/coding-style.html),
  except for kernel-only types and macros: use `uint32_t`, not `u32`.
- Keep it small: C99 and POSIX, one source file, no new dependency.
- Code, comments and commit messages are in English. Messages shown to the
  user go through `_()`; run `make pot` after changing one, then update `po/`.
- Bump `SCALE_VERSION` when a scale or a workload changes.
- `make check` must pass without compiler warnings.

## AI-assisted changes

They are accepted. Say so in the commit message and name the tool. You must
have read, understood and tested the change, and be able to explain it.
