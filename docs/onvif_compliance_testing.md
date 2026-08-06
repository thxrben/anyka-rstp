# ONVIF Compliance Testing

`test/onvif_compliance_test.py` tests this project's ONVIF service using a
real schema-validating client (`onvif-zeep`, the same library family
[Frigate](https://frigate.video) uses for PTZ), not just `curl`.

## Why curl isn't enough

`curl` only proves *a* SOAP response comes back and looks plausible. It
does not catch schema-shape bugs: a misnamed element, wrong element order
within an `xsd:sequence`, or a missing-but-expected element can all
produce XML that *looks* fine to the eye but that a real ONVIF client
library either silently fails to parse (dumping the data into an
"unparsed" bucket instead of the field a caller actually reads) or
rejects outright. `onvif-zeep` parses responses against the actual ONVIF
WSDL/XSD files, so it catches exactly this class of bug.

## Running it

```sh
python3 -m venv venv
venv/bin/pip install onvif-zeep
venv/bin/python3 test/onvif_compliance_test.py <camera-ip> [onvif-port, default 8080]
```

Exits non-zero and prints a summary of failed steps if anything breaks.

## What it exercises

Mimics a real ONVIF PTZ client's init sequence end to end: `update_xaddrs`
(→ `GetCapabilities`), `GetDeviceInformation`, `GetCapabilities`,
`GetProfiles` (and checks the profile has an embedded `PTZConfiguration`),
`GetStreamUri`, PTZ `GetConfigurations`, `GetConfigurationOptions` (checks
`RelativePanTiltTranslationSpace` is present), `GetNodes`/`GetNode`,
`GetStatus`, `ContinuousMove`, `Stop`.

## Bugs this test caught (2026-08-06)

Written after Frigate reported "ONVIF initialization failed" and showed
no PTZ buttons against an earlier version of this server, despite working
fine against the vendor `anyka_ipc` firmware's own ONVIF stack. A Ghidra
decompile of `anyka_ipc`'s real (proven Frigate-compatible) SOAP response
builders provided a reference to compare against - see the project's
memory system (`rtsp-poc-vi-dev-attr-crash-fix.md`, round 26) for the full
research writeup. Two concrete bugs were found and fixed using the two
methods together:

1. **`GetProfiles` never embedded a `PTZConfiguration` in the profile.** A
   client checking `profile.PTZConfiguration` to decide whether PTZ is
   even available would see `None` and skip PTZ setup entirely - the
   most likely root cause of "no PTZ buttons". Fixed by embedding the
   same `PTZConfiguration` content the PTZ service's own
   `GetConfigurations` returns, matching `anyka_ipc`'s own behavior of
   reusing one content-builder in both places.

2. **`GetConfigurationOptions` and `GetNodes`/`GetNode` were entirely
   unimplemented**, falling through to a generic SOAP Fault. Real ONVIF
   PTZ clients commonly call these during setup. Implemented both.

3. **A schema-element-name bug only the zeep test itself could have
   caught**: this project initially "corrected" the real ONVIF WSDL
   schema's element name `DefaultAbsolutePantTiltPositionSpace` (note the
   extra "t" in "Pant") to the more intuitive `DefaultAbsolutePanTilt...`
   spelling, assuming `anyka_ipc`'s own use of the misspelled name (found
   during the Ghidra research) was a firmware bug. **It wasn't** - the
   misspelling is genuinely part of the real ONVIF ver20 PTZ schema.
   Running the "corrected" version through this test showed every field
   in `PTZConfiguration` from `DefaultAbsolutePantTiltPositionSpace`
   onward silently failing to bind to its named field (zeep dumped them
   all into an internal unparsed-elements bucket instead) - because
   `xsd:sequence` matching is positional, one misnamed element broke
   binding for every element after it too, not just itself. Reverted to
   the schema-correct (if oddly spelled) name; confirmed via a re-run
   that every field now binds correctly with real values.

**Lesson**: don't "fix" an ONVIF field name that looks like a typo without
checking the real WSDL/XSD first - what looks like a firmware bug from a
single decompiled binary might be the actual (if unfortunate) spec.

## Current status

All steps pass as of the last run recorded in this file's git history -
see `docs/ptz_test_findings.md` for the separate, still-open question of
whether PTZ commands cause real physical movement (a driver-level
question, independent of ONVIF protocol correctness, which is what this
test suite covers).
