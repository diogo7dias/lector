# Audit evidence, pre-0.66.0

Repro scripts for the release audit of `lector-0.65.0..main` (b2bd3d4573). Audit only: no fixes here.

| Finding | Proof |
| --- | --- |
| B1: a TXT book reopens at the wrong text after the update | `migrate_065.py` (steps in its header), frames in `evidence/` |
| B2: `sim/node_modules` is a tracked symlink to an absolute path | `git ls-files -s sim/node_modules` prints mode 120000 |
| B3: the GT911 INT gating from #624 is not in the pinned SDK | `./sdk-pin-check.sh` exits 1 |

`evidence/txt-0.65.0-page41-line295.png`: the 0.65.0 release image, page 41 of 546, text at line 295.
`evidence/txt-main-page41-line308.png`: main on the same card, page 41 of 522, text at line 308.
