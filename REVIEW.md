<!-- openrabbit:review-template v1 -->
# Review rules for RESMP-DEV/lapis

## What matters

- Sessions, attention and keyboard ownership each have one owner, and a live preview never takes input or resizes a terminal.
- A component lands with its status table row updated, its receipt dated and its milestone acceptance stated.
- The UI stays responsive under load, and the test host matches the change.
- Work is sized into independent pull requests: one milestone, one pull request.

## Blocking

- A change that gives a live preview keyboard focus or input, or resizes the terminal for it.
- A change that marks a manual review checkpoint complete on the strength of a tool exit code alone.
- A component change with no status table row or dated receipt in the same pull request.

## Accepted

- A throttled live preview that is off by default and takes no input.
- Test host differences that `CONTRIBUTING.md` documents.
- Visual choices that follow the documented visual and motion direction.

## Severity calibration

- **critical:** Data loss, or a change that steals input in the stage.
- **high:** An architecture boundary or keyboard-ownership violation; a responsiveness regression on the documented hardware.
- **medium:** A missing receipt, a stale status table, a test host mismatch.
- **low:** Polish and naming outside the documented motion direction.

## Verification

- `just quality` passes on the change, on the test host the change targets.
- A UI change shows the before and after on that host in the PR body.
