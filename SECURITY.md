# Security policy

## Reporting a problem

Please do not open a public issue for a security problem.

Report it privately through GitHub:
[Report a vulnerability](https://github.com/Khang5687/throwback32/security/advisories/new)
(Security tab, then "Report a vulnerability").

Include what you found, the Throwback32 version, the phone and Android
version, and the steps or a small test that shows the problem. You will get
a reply as soon as possible. Please give us time to fix it before you make it
public.

## Scope

Throwback32 runs 32-bit apps inside its own app sandbox. In scope:

- a guest app reaching files or data of other guest apps or of Throwback32
  that it should not;
- a guest app escaping the container's memory or syscall layer;
- problems in how Throwback32 imports, stores or launches APKs.

Out of scope: bugs in the games themselves, and problems that need root or a
modified phone.

## Supported versions

Only the latest release gets fixes.
