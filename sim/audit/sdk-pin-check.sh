#!/bin/bash
# Audit pre-0.66.0, finding B2: PR #624 pinned freeink-sdk at 910368e (GT911 INT gating).
# Later PRs (#626, #641) pinned SDK commits that do not contain it, so main builds without it.
# Exit 0 when the pinned SDK contains the commit, 1 when it does not.
set -eu
cd "$(dirname "$0")/../.."
want=910368e777525ea3053bd741eb3ebf151f591606
pin=$(git ls-tree HEAD freeink-sdk | awk '{print $3}')
if git -C freeink-sdk merge-base --is-ancestor "$want" "$pin"; then
  echo "OK: pinned SDK $pin contains $want (GT911 INT gating)"
else
  echo "FAIL: pinned SDK $pin does not contain $want (GT911 INT gating from #624)"
  echo "INT handler references in InputManager: $(grep -rc 'attachInterrupt' freeink-sdk/libs/hardware/InputManager/src | awk -F: '{s+=$2} END {print s}')"
  exit 1
fi
