#!/usr/bin/env python3
"""Real ONVIF compliance test against anyka_rtsp_poc, using the same
zeep/WSDL-based library family Frigate uses (`onvif-zeep`). Mimics a real
ONVIF PTZ client's init sequence: connect -> update_xaddrs (GetCapabilities)
-> GetDeviceInformation -> GetProfiles -> GetStreamUri -> PTZ
GetConfigurations -> GetConfigurationOptions -> GetNodes/GetNode ->
GetStatus -> ContinuousMove -> Stop.

Why this exists: a plain `curl` test only proves *a* SOAP response comes
back, not that a real WSDL-schema-validating client can actually parse it.
`onvif-zeep` validates against the real ONVIF WSDL/XSD, so it catches
class of bugs curl can't - e.g. a misnamed/misordered XML element silently
landing in zeep's "unparsed" bucket instead of binding to the field a
client actually reads. This exact test caught two real bugs during
development (2026-08-06) - see docs/onvif_compliance_testing.md.

Usage:
    python3 -m venv venv && venv/bin/pip install onvif-zeep
    venv/bin/python3 test/onvif_compliance_test.py [host] [onvif_port]

Each step is wrapped so one failure doesn't stop the rest from running,
and the exact exception (a real schema validation error if the XML shape
is invalid) is printed.
"""
import sys
import traceback

from onvif import ONVIFCamera

HOST = sys.argv[1] if len(sys.argv) > 1 else "10.252.99.15"
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 8080
USER = "admin"  # this server has no real auth - see README.md - any value works
PASS = "admin"

failures = []

def step(name, fn):
    print(f"\n=== {name} ===")
    try:
        result = fn()
        print(f"OK: {result}")
        return result
    except Exception as e:
        print(f"FAILED: {type(e).__name__}: {e}")
        traceback.print_exc(limit=3)
        failures.append(name)
        return None

cam = ONVIFCamera(HOST, PORT, USER, PASS)

step("update_xaddrs (calls GetCapabilities internally)", lambda: cam.update_xaddrs())

devicemgmt = cam.create_devicemgmt_service()
step("GetDeviceInformation", lambda: devicemgmt.GetDeviceInformation())
step("GetCapabilities(Category=All)", lambda: devicemgmt.GetCapabilities({'Category': 'All'}))

media = cam.create_media_service()
profiles = step("GetProfiles", lambda: media.GetProfiles())

profile_token = None
if profiles:
    profile_token = profiles[0].token
    print(f"profile token = {profile_token}")
    ptz_cfg = getattr(profiles[0], 'PTZConfiguration', None)
    print(f"profile has PTZConfiguration = {ptz_cfg is not None}")
    if ptz_cfg is None:
        failures.append("GetProfiles: no embedded PTZConfiguration")

step("GetStreamUri", lambda: media.GetStreamUri({
    'StreamSetup': {'Stream': 'RTP-Unicast', 'Transport': {'Protocol': 'RTSP'}},
    'ProfileToken': profile_token,
}) if profile_token else (_ for _ in ()).throw(Exception("no profile token")))

ptz = cam.create_ptz_service()

configs = step("PTZ GetConfigurations", lambda: ptz.GetConfigurations())

config_token = None
if configs:
    config_token = configs[0].token
    print(f"ptz config token = {config_token}")

if config_token:
    options = step("PTZ GetConfigurationOptions", lambda: ptz.GetConfigurationOptions({
        'ConfigurationToken': config_token
    }))
    if options:
        spaces = getattr(options, 'Spaces', None)
        rel = getattr(spaces, 'RelativePanTiltTranslationSpace', None) if spaces else None
        print(f"RelativePanTiltTranslationSpace = {rel}")
        if not rel:
            failures.append("GetConfigurationOptions: no RelativePanTiltTranslationSpace")

nodes = step("PTZ GetNodes", lambda: ptz.GetNodes())
if nodes:
    node_token = nodes[0].token
    print(f"ptz node token = {node_token}")
    step("PTZ GetNode (singular)", lambda: ptz.GetNode({'NodeToken': node_token}))

if profile_token:
    step("PTZ GetStatus", lambda: ptz.GetStatus({'ProfileToken': profile_token}))
    step("PTZ ContinuousMove (pan+)", lambda: ptz.ContinuousMove({
        'ProfileToken': profile_token,
        'Velocity': {'PanTilt': {'x': 0.5, 'y': 0.0}},
    }))
    step("PTZ Stop", lambda: ptz.Stop({'ProfileToken': profile_token, 'PanTilt': True}))

print(f"\n=== DONE: {len(failures)} failure(s) ===")
if failures:
    for f in failures:
        print(f"  - {f}")
    sys.exit(1)
