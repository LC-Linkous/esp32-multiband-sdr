## What and why

<!-- One topic per pull request. Link the issue, if there is one. -->

## Tested

- [ ] `tests/test.sh` ends with "all passed"
- [ ] Firmware builds, if `src/firmware` changed
- [ ] On a board: <!-- board, frequency, what you saw. Or "not tested on a board" -->
- [ ] `CHANGELOG.md` updated, if the change is noticeable

## Notes

<!-- Delete what does not apply. -->
- The USB protocol changes: firmware and host program must be updated together. `PROTOCOL` is incremented if required, `src/README.md` is updated.
- New evidence for a frequency or decoder: *off the air* or *synthetic*. The table in `docs/` is updated.
