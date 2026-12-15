# Security policy

## Supported versions

Only the latest `bNNN` pre-release on the [releases page](https://github.com/dreikk91/persona4-psp/releases) gets fixes. Older builds are not patched; update first and check whether the problem is still there.

## What counts

- The Windows preparation utility (`Prepare P4.exe`, `tools/`): its downloads, self-updater, archive extraction, or anything that runs code or writes files outside the folders you chose.
- The PSP EBOOT doing something it should not, such as writing outside `PSP/GAME/P4` and `PSP/SAVEDATA`.
- A release asset that does not match its `SHA256SUMS.txt`.

Crashes, hangs and rendering faults in the game are ordinary bugs: open an issue for those.

## Reporting

Report privately through [Security → Report a vulnerability](https://github.com/dreikk91/persona4-psp/security/advisories/new). Do not open a public issue. Include the build number, what you did, and what happened.

This is a one-person hobby project, so there is no response-time guarantee. You will get an answer in the advisory thread, and a fix ships in the next pre-release with credit unless you ask otherwise.
