# Contributing

Thanks for helping. This fork is a shared project among friends and open to others. Questions are fine as issues.

## Ways to help

- **Reception reports.** Everything so far was measured on one board, and most ranges are unverified. Use the issue template. Negative
  results count.
- **Windows and Linux.** Nobody has confirmed them with a real board yet, see [Tested](docs/firmware-install.md#tested).
- **Tests.** The gaps are listed in [Test coverage](docs/test-coverage.md#next-steps-by-value).
- **Decoders.** See [Adding a narrowband decoder](docs/decoders.md#adding-a-narrowband-decoder).
- **Documentation.** Whatever was unclear to you is unclear to the next person.

## Scope

**Receive only.** The project does not transmit, and changes that add transmission are not accepted. The same applies to the decryption of
encrypted content. Rules for reception differ between countries; follow yours.

## Making a change

1. For larger changes, open an issue first.
2. Create a branch from `main`. One topic per pull request.
3. Run `tests/test.sh`. The last line must be `all passed`. If you fix a bug, add a check that fails without the fix.
4. State in the pull request what was tested on a board, and what was not. That is no obstacle, but it has to be known.
5. If the USB protocol changes, change firmware and host program together, increment `PROTOCOL` in `protocol.h` if old and new versions do
   not work together, and update `src/README.md`.
6. Add a line to [CHANGELOG.md](CHANGELOG.md) under *Unreleased*, if users or developers will notice the change.

## Code

- C in the kernel coding style: tabs, 80 columns, comments that explain the reason. The original was checked with the Linux kernel's
  `checkpatch.pl --strict`.
- Start new files with `SPDX-License-Identifier: GPL-3.0-only`.
- **Data off the air, from USB, from files and from the network is untrusted.** Check lengths before use.
- No new dependencies without discussion. The page and the host program need none so far.

## Evidence

Keep the distinction the original makes. *Off the air*: received from a real transmitter. *Synthetic*: generated signals only. Mark
calculated values as such, and do not call something verified without a control, for example the transmitter switched off.

## Images and recordings

New images go to `media/`, not to `media/original/`. Mask names, identifiers and addresses of other people in images, packet lists and
recordings.

## Security

The page and the `rtl_tcp` server have no password. `-A` opens both to the network, so use it only where you trust everyone.

## License and credit

Contributions are licensed under GPL-3.0, like the project. Say so if code comes from elsewhere, and name the source and its license. If
you used an LLM, review and test the result yourself. Add yourself to [CONTRIBUTORS.md](CONTRIBUTORS.md) in your first pull request.
