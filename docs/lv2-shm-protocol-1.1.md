# The Anton plugin's UI over shared memory: protocol 1.1

**Folded into `docs/lv2-shm-protocol.md` as minor 1** (final for implementation, 2026-12-17;
reviews by plugin-widgets, anton-zynthian, electra-engine). This file held the drafts: revision 1
(110ea83) and revision 2 (4a28d6c); their history is in git.

Where the draft's sections now live in `docs/lv2-shm-protocol.md`:

| Draft | Main document |
| --- | --- |
| A. `PAGE_GENS` | §11 |
| B. The watch set (`watch_pages`, the served set) | §12; the field in §5.2 (offset 40) |
| C. `PAGE_VIEW` entries (pool, directory, bursts) | §13 (`PAGE_VIEWS`) |
| D. The writer: threads, scheduling, latency | §14; §7 for the publisher's part |
| E. Compatibility | §15; header, `features` and section ids in §2.1-§2.2 |
| F. Tests | §16 |
| G. Dropped from the first draft, how the review points were taken | Appendix A |
| H. Sketches | §13.7 (reader), §14.5 (worker) |
| Open points | settled (open point 1: §14.1) or to measure (§17) |
