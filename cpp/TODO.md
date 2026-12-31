# C++ Implementation Status & Roadmap

## Ongoing C++ Maintenance & UX

### Solver & Post-Processing Enhancements
- [ ] Support non-bitvector quantified theories (unbounded integers, arrays) if required by future domains.
- [ ] A portfolio driver for post-processing. With the default options `--seed` does not change the result on
      any benchmark Program, so diversity has to be asked for: `--post-process-score program-length,random` breaks
      ties by seed and reaches different local optima. Run several seeds in one process, share the resynthesis
      cache between them and keep the shortest program.
- [ ] Decide tight resynthesis windows without the solver. A single-output window whose instruction budget equals its
      essential inputs minus one can only be a read-once AND/OR/XOR formula over those inputs; enumerating them
      settles 60-70% of the solver time, nearly all of which goes into refutations. That should make
      6-instruction windows affordable (today they reach shorter programs at 10-60 times the run time). Cache
      keys that are canonical under input permutation would save a further 15% of the solver calls.
- [ ] Resynthesis windows across shared instructions. Windows only grow through operands that nothing else
      reads, so an instruction that is read twice is never rewritten together with its readers. Such windows have
      several outputs; reproduce them exactly first, then give them compatible observability don't-cares.
- [ ] Lookup tables (`--lut3`): the result depends on which model the solver returns for a window, more than
      it does for gates (the same Program ends between 12 and 14 tables). The portfolio driver above is the
      first remedy; a `resynthesis` that prefers the windows whose replacement frees the most instructions is
      another.
- [ ] Lookup tables: windows of four tables take about thirty times as long as windows of three, so the default is
      three. Try deciding the smaller program lengths first, and compare the solver encodings on a fixed set of
      windows: on whole runs their differences drown in the differences of the search paths.
- [ ] Lookup tables: `replacement` shuffles all sets of up to three sources and keeps the first
      `--post-process-replace-patience` that fit. Try the sets that free an operand of the instruction first.
- [ ] Associative sharing generator (re-associate chains of one operator to share sub-terms). Low priority:
      greedy common-pair extraction finds nothing to gain in any program the current search ends with.
