#include "onvif_server.h"
#include "anyka_ptz.h"
#include "onvif_auth.h"
#include "onvif_util.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define REQUEST_BUF_SIZE 16384
#define RESPONSE_BUF_SIZE 8192
#define RECV_TIMEOUT_SEC 5 /* a stuck/slow client can't hang this thread forever */

static int g_http_port;
static int g_rtsp_port;
static char g_local_ip[16] = "0.0.0.0";

/* Case-insensitive substring search - HTTP header names/values and SOAP
 * operation names appear with inconsistent casing across real clients. */
static const char *stristr(const char *haystack, size_t haystack_len, const char *needle) {
    size_t needle_len = strlen(needle);
    if (needle_len == 0 || haystack_len < needle_len) {
        return NULL;
    }
    for (size_t i = 0; i + needle_len <= haystack_len; i++) {
        size_t j = 0;
        for (; j < needle_len; j++) {
            char a = haystack[i + j];
            char b = needle[j];
            if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
            if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
            if (a != b) break;
        }
        if (j == needle_len) {
            return haystack + i;
        }
    }
    return NULL;
}

static void utc_now_iso8601(char *out, size_t out_size) {
    time_t t = time(NULL);
    struct tm tm_utc;
    gmtime_r(&t, &tm_utc);
    strftime(out, out_size, "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
}

/* ---------------------------------------------------------------------- *
 * SOAP response builders - one per supported operation. Deliberately
 * minimal XML (only the fields a basic client actually needs), not full
 * schema-valid ONVIF responses. All return the number of bytes written.
 *
 * 2026-08-06: reworked after Frigate reported "ONVIF initialization
 * failed" and showed no PTZ buttons against this server, despite working
 * fine against the real anyka_ipc firmware's own ONVIF stack. A Ghidra
 * research pass decompiled anyka_ipc's actual SOAP response builders for
 * comparison (see docs/ptz_motors.md and the session's memory system for
 * the full report) and found several concrete gaps, fixed here:
 *   - GetProfiles never embedded a PTZConfiguration in the profile - a
 *     PTZ client checking profile.PTZConfiguration to decide whether PTZ
 *     is available would see none and skip PTZ setup entirely. This is
 *     the most likely root cause of "no PTZ buttons".
 *   - GetConfigurationOptions and GetNodes/GetNode weren't implemented at
 *     all (fell through to a generic SOAP Fault) - both are operations a
 *     real ONVIF PTZ client commonly calls during init to learn what
 *     move spaces/limits/presets are supported.
 *   - Every response only declared the 1-2 XML namespaces it directly
 *     used; anyka_ipc's real envelope wrapper declares the full ONVIF
 *     namespace set on every single response regardless of operation -
 *     replicated here since it's cheap and removes any doubt about
 *     namespace-binding-related client parsing issues.
 * One thing this research explicitly RULED OUT: anyka_ipc does not use
 * the `TranslationSpaceFov` URI variant anywhere (confirmed via string
 * search - zero hits), only the plain `TranslationGenericSpace` used
 * below - so Frigate's autotracking-specific Fov requirement was never
 * the actual blocker here (autotracking may still not activate without
 * it, but basic PTZ button support doesn't depend on it). Also ruled
 * out: WS-Security/auth - none of the operations below require it in the
 * real firmware's own code path either, matching this server's existing
 * open-access design.
 * ---------------------------------------------------------------------- */

/* Full ONVIF namespace set, matching every prefix anyka_ipc's own SOAP
 * envelope wrapper declares on every response (verified via decompile) -
 * deliberately declared even where a given response doesn't use most of
 * them, since that's what the known-Frigate-compatible real firmware
 * does and it costs nothing. Namespace PREFIX strings don't need to
 * match between implementations (XML resolves by URI, not prefix text) -
 * keeping "soap:"/"tds:"/etc. as already used throughout this file. */
#define SOAP_NS_DECLS \
    "xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" " \
    "xmlns:tt=\"http://www.onvif.org/ver10/schema\" " \
    "xmlns:tds=\"http://www.onvif.org/ver10/device/wsdl\" " \
    "xmlns:trt=\"http://www.onvif.org/ver10/media/wsdl\" " \
    "xmlns:tev=\"http://www.onvif.org/ver10/events/wsdl\" " \
    "xmlns:timg=\"http://www.onvif.org/ver20/imaging/wsdl\" " \
    "xmlns:tptz=\"http://www.onvif.org/ver20/ptz/wsdl\" " \
    "xmlns:tmd=\"http://www.onvif.org/ver10/deviceIO/wsdl\" " \
    "xmlns:ter=\"http://www.onvif.org/ver10/error\""

/* Shared PTZ "spaces" fragment - used identically by GetConfigurationOptions
 * and GetNodes/GetNode, matching anyka_ipc's own reuse of a single builder
 * (FUN_0012c4d4) for both. Pan/Tilt only - this project has no zoom motor,
 * so Zoom spaces are deliberately omitted rather than faking support for a
 * capability that doesn't exist. Ranges are normalized [-1,1] (position/
 * translation/velocity) or [0,1] (speed), the conventional ONVIF meaning of
 * a "GenericSpace" URI (as opposed to a physical/device-native space) -
 * this project has no confirmed steps-per-degree conversion factor (see
 * docs/ptz_motors.md) to offer a physical space instead. */
#define PTZ_SPACES_XML \
    "<tt:AbsolutePanTiltPositionSpace>" \
    "<tt:URI>http://www.onvif.org/ver10/tptz/PanTiltSpaces/PositionGenericSpace</tt:URI>" \
    "<tt:XRange><tt:Min>-1</tt:Min><tt:Max>1</tt:Max></tt:XRange>" \
    "<tt:YRange><tt:Min>-1</tt:Min><tt:Max>1</tt:Max></tt:YRange>" \
    "</tt:AbsolutePanTiltPositionSpace>" \
    "<tt:RelativePanTiltTranslationSpace>" \
    "<tt:URI>http://www.onvif.org/ver10/tptz/PanTiltSpaces/TranslationGenericSpace</tt:URI>" \
    "<tt:XRange><tt:Min>-1</tt:Min><tt:Max>1</tt:Max></tt:XRange>" \
    "<tt:YRange><tt:Min>-1</tt:Min><tt:Max>1</tt:Max></tt:YRange>" \
    "</tt:RelativePanTiltTranslationSpace>" \
    "<tt:ContinuousPanTiltVelocitySpace>" \
    "<tt:URI>http://www.onvif.org/ver10/tptz/PanTiltSpaces/VelocityGenericSpace</tt:URI>" \
    "<tt:XRange><tt:Min>-1</tt:Min><tt:Max>1</tt:Max></tt:XRange>" \
    "<tt:YRange><tt:Min>-1</tt:Min><tt:Max>1</tt:Max></tt:YRange>" \
    "</tt:ContinuousPanTiltVelocitySpace>" \
    "<tt:PanTiltSpeedSpace>" \
    "<tt:URI>http://www.onvif.org/ver10/tptz/PanTiltSpaces/GenericSpeedSpace</tt:URI>" \
    "<tt:XRange><tt:Min>0</tt:Min><tt:Max>1</tt:Max></tt:XRange>" \
    "</tt:PanTiltSpeedSpace>"

/* Shared PTZConfiguration body (Default*Space elements + PanTiltLimits) -
 * used both standalone (PTZ service GetConfigurations) and embedded
 * inside a Profile (Media service GetProfiles), matching anyka_ipc's own
 * reuse of a single content-builder (FUN_00124ff0) in both places.
 *
 * IMPORTANT: "DefaultAbsolutePantTiltPositionSpace" (extra "t" in "Pant")
 * below is NOT a typo to fix - this project initially "corrected" it to
 * the intuitive spelling and that broke real-world interop. Verified
 * 2026-08-06 with a real zeep-based ONVIF client (the same library
 * family Frigate uses) against a build using the "corrected" spelling:
 * zeep's own generated schema expects the misspelled name (confirmed
 * directly from its printed field keys), and because XSD sequence
 * elements are matched positionally, one misnamed element caused EVERY
 * subsequent element in this same structure to fail binding too (all
 * silently dumped into zeep's unparsed-elements bucket instead of their
 * named fields) - not just the one field. This exact misspelling is
 * apparently baked into the real ONVIF ver20 PTZ schema itself (anyka_ipc
 * was schema-correct, not buggy, matching the earlier Ghidra finding).
 * Do not "fix" this spelling again without re-verifying against a real
 * schema-validating client first. */
#define PTZ_CONFIG_DEFAULTS_XML \
    "<tt:DefaultAbsolutePantTiltPositionSpace>http://www.onvif.org/ver10/tptz/PanTiltSpaces/PositionGenericSpace</tt:DefaultAbsolutePantTiltPositionSpace>" \
    "<tt:DefaultRelativePanTiltTranslationSpace>http://www.onvif.org/ver10/tptz/PanTiltSpaces/TranslationGenericSpace</tt:DefaultRelativePanTiltTranslationSpace>" \
    "<tt:DefaultContinuousPanTiltVelocitySpace>http://www.onvif.org/ver10/tptz/PanTiltSpaces/VelocityGenericSpace</tt:DefaultContinuousPanTiltVelocitySpace>" \
    "<tt:DefaultPTZSpeed><tt:PanTilt x=\"0.5\" y=\"0.5\" " \
    "space=\"http://www.onvif.org/ver10/tptz/PanTiltSpaces/GenericSpeedSpace\"/></tt:DefaultPTZSpeed>" \
    "<tt:DefaultPTZTimeout>PT1S</tt:DefaultPTZTimeout>" \
    "<tt:PanTiltLimits><tt:Range>" \
    "<tt:URI>http://www.onvif.org/ver10/tptz/PanTiltSpaces/PositionGenericSpace</tt:URI>" \
    "<tt:XRange><tt:Min>-1</tt:Min><tt:Max>1</tt:Max></tt:XRange>" \
    "<tt:YRange><tt:Min>-1</tt:Min><tt:Max>1</tt:Max></tt:YRange>" \
    "</tt:Range></tt:PanTiltLimits>"

static int soap_fault(char *out, size_t out_size, const char *reason) {
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope " SOAP_NS_DECLS ">"
        "<soap:Body><soap:Fault>"
        "<soap:Code><soap:Value>soap:Receiver</soap:Value></soap:Code>"
        "<soap:Reason><soap:Text xml:lang=\"en\">%s</soap:Text></soap:Reason>"
        "</soap:Fault></soap:Body></soap:Envelope>",
        reason);
}

/* Sender-fault variant (client's fault, not ours) with the ONVIF-standard
 * ter:NotAuthorized subcode - used when onvif_auth_check rejects a
 * request. Paired with HTTP 401 at the call site. */
static int soap_auth_fault(char *out, size_t out_size) {
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope " SOAP_NS_DECLS ">"
        "<soap:Body><soap:Fault>"
        "<soap:Code><soap:Value>soap:Sender</soap:Value>"
        "<soap:Subcode><soap:Value>ter:NotAuthorized</soap:Value></soap:Subcode></soap:Code>"
        "<soap:Reason><soap:Text xml:lang=\"en\">Sender not authorized</soap:Text></soap:Reason>"
        "</soap:Fault></soap:Body></soap:Envelope>");
}

static int handle_get_device_information(char *out, size_t out_size) {
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope " SOAP_NS_DECLS ">"
        "<soap:Body><tds:GetDeviceInformationResponse>"
        "<tds:Manufacturer>Anyka</tds:Manufacturer>"
        "<tds:Model>AK3918EV331</tds:Model>"
        "<tds:FirmwareVersion>anyka-rtsp-poc</tds:FirmwareVersion>"
        "<tds:SerialNumber>anyka-rtsp-poc</tds:SerialNumber>"
        "<tds:HardwareId>AK3918EV331</tds:HardwareId>"
        "</tds:GetDeviceInformationResponse></soap:Body></soap:Envelope>");
}

static int handle_get_system_date_and_time(char *out, size_t out_size) {
    time_t t = time(NULL);
    struct tm tm_utc;
    gmtime_r(&t, &tm_utc);
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope " SOAP_NS_DECLS ">"
        "<soap:Body><tds:GetSystemDateAndTimeResponse><tds:SystemDateAndTime>"
        "<tt:DateTimeType>NTP</tt:DateTimeType>"
        "<tt:DaylightSavings>false</tt:DaylightSavings>"
        "<tt:UTCDateTime>"
        "<tt:Time><tt:Hour>%d</tt:Hour><tt:Minute>%d</tt:Minute><tt:Second>%d</tt:Second></tt:Time>"
        "<tt:Date><tt:Year>%d</tt:Year><tt:Month>%d</tt:Month><tt:Day>%d</tt:Day></tt:Date>"
        "</tt:UTCDateTime>"
        "</tds:SystemDateAndTime></tds:GetSystemDateAndTimeResponse></soap:Body></soap:Envelope>",
        tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec, tm_utc.tm_year + 1900, tm_utc.tm_mon + 1,
        tm_utc.tm_mday);
}

static int handle_get_capabilities(char *out, size_t out_size) {
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope " SOAP_NS_DECLS ">"
        "<soap:Body><tds:GetCapabilitiesResponse><tds:Capabilities>"
        "<tt:Device><tt:XAddr>http://%s:%d/onvif/device_service</tt:XAddr></tt:Device>"
        "<tt:Media><tt:XAddr>http://%s:%d/onvif/media_service</tt:XAddr>"
        "<tt:StreamingCapabilities>"
        "<tt:RTPMulticast>false</tt:RTPMulticast>"
        "<tt:RTP_TCP>true</tt:RTP_TCP>"
        "<tt:RTP_RTSP_TCP>true</tt:RTP_RTSP_TCP>"
        "</tt:StreamingCapabilities>"
        "<tt:Extension><tt:ProfileCapabilities><tt:MaximumNumberOfProfiles>1</tt:MaximumNumberOfProfiles>"
        "</tt:ProfileCapabilities></tt:Extension>"
        "</tt:Media>"
        "<tt:PTZ><tt:XAddr>http://%s:%d/onvif/ptz_service</tt:XAddr></tt:PTZ>"
        "</tds:Capabilities></tds:GetCapabilitiesResponse></soap:Body></soap:Envelope>",
        g_local_ip, g_http_port, g_local_ip, g_http_port, g_local_ip, g_http_port);
}

static int handle_get_profiles(char *out, size_t out_size) {
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope " SOAP_NS_DECLS ">"
        "<soap:Body><trt:GetProfilesResponse>"
        "<trt:Profiles token=\"profile_1\" fixed=\"true\">"
        "<tt:Name>MainProfile</tt:Name>"
        "<tt:VideoSourceConfiguration token=\"vsc_1\">"
        "<tt:Name>VideoSourceConfig</tt:Name><tt:UseCount>1</tt:UseCount>"
        "<tt:SourceToken>vs_1</tt:SourceToken>"
        "<tt:Bounds x=\"0\" y=\"0\" width=\"1280\" height=\"720\"/>"
        "</tt:VideoSourceConfiguration>"
        "<tt:VideoEncoderConfiguration token=\"vec_1\">"
        "<tt:Name>VideoEncoderConfig</tt:Name><tt:UseCount>1</tt:UseCount>"
        "<tt:Encoding>H264</tt:Encoding>"
        "<tt:Resolution><tt:Width>1280</tt:Width><tt:Height>720</tt:Height></tt:Resolution>"
        "<tt:RateControl><tt:FrameRateLimit>15</tt:FrameRateLimit>"
        "<tt:EncodingInterval>1</tt:EncodingInterval>"
        "<tt:BitrateLimit>10000</tt:BitrateLimit></tt:RateControl>"
        "</tt:VideoEncoderConfiguration>"
        /* Embedded PTZConfiguration - see this file's 2026-08-06 header
         * note. Uses tt: (not tptz:) as the wrapping prefix here,
         * matching anyka_ipc's own distinction between "PTZConfiguration
         * embedded in a Profile" (tt:) vs. "PTZConfiguration as a direct
         * PTZ-service response item" (tptz:, see
         * handle_ptz_get_configurations below) - same inner content
         * either way. */
        "<tt:PTZConfiguration token=\"ptz_1\">"
        "<tt:Name>PTZConfig</tt:Name><tt:UseCount>1</tt:UseCount>"
        "<tt:NodeToken>ptz_node_1</tt:NodeToken>"
        PTZ_CONFIG_DEFAULTS_XML
        "</tt:PTZConfiguration>"
        "</trt:Profiles>"
        "</trt:GetProfilesResponse></soap:Body></soap:Envelope>");
}

static int handle_get_stream_uri(char *out, size_t out_size) {
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope " SOAP_NS_DECLS ">"
        "<soap:Body><trt:GetStreamUriResponse><trt:MediaUri>"
        "<tt:Uri>rtsp://%s:%d/video</tt:Uri>"
        "<tt:InvalidAfterConnect>false</tt:InvalidAfterConnect>"
        "<tt:InvalidAfterReboot>false</tt:InvalidAfterReboot>"
        "<tt:Timeout>PT30S</tt:Timeout>"
        "</trt:MediaUri></trt:GetStreamUriResponse></soap:Body></soap:Envelope>",
        g_local_ip, g_rtsp_port);
}

static int handle_ptz_get_configurations(char *out, size_t out_size) {
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope " SOAP_NS_DECLS ">"
        "<soap:Body><tptz:GetConfigurationsResponse>"
        "<tptz:PTZConfiguration token=\"ptz_1\">"
        "<tt:Name>PTZConfig</tt:Name><tt:UseCount>1</tt:UseCount>"
        "<tt:NodeToken>ptz_node_1</tt:NodeToken>"
        PTZ_CONFIG_DEFAULTS_XML
        "</tptz:PTZConfiguration>"
        "</tptz:GetConfigurationsResponse></soap:Body></soap:Envelope>");
}

/* NEW 2026-08-06 - previously unimplemented, fell through to a generic
 * SOAP Fault. A real ONVIF PTZ client commonly calls this during setup
 * to learn which move spaces (absolute/relative/continuous) and what
 * numeric ranges/timeout bounds this device supports - see this file's
 * header note and PTZ_SPACES_XML's comment for the space/range choices. */
static int handle_ptz_get_configuration_options(char *out, size_t out_size) {
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope " SOAP_NS_DECLS ">"
        "<soap:Body><tptz:GetConfigurationOptionsResponse><tptz:PTZConfigurationOptions>"
        "<tt:Spaces>" PTZ_SPACES_XML "</tt:Spaces>"
        "<tt:PTZTimeout><tt:Min>PT0S</tt:Min><tt:Max>PT10S</tt:Max></tt:PTZTimeout>"
        "</tptz:PTZConfigurationOptions></tptz:GetConfigurationOptionsResponse>"
        "</soap:Body></soap:Envelope>");
}

/* NEW 2026-08-06 - previously unimplemented (both GetNodes/plural and
 * GetNode/singular). Real ONVIF PTZ clients (including, per the Ghidra
 * research behind this rewrite, real ONVIF NVR software generally)
 * commonly enumerate PTZ nodes during init - a device advertising PTZ
 * capability but never answering this is a plausible reason a client
 * gives up on PTZ setup entirely. Same PTZNode content for both the
 * singular and plural forms since this project only ever has one node. */
static int handle_ptz_get_nodes(bool singular, char *out, size_t out_size) {
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope " SOAP_NS_DECLS ">"
        "<soap:Body><tptz:%s>"
        "<tptz:PTZNode token=\"ptz_node_1\" FixedHomePosition=\"false\">"
        "<tt:Name>PTZNode</tt:Name>"
        "<tt:SupportedPTZSpaces>" PTZ_SPACES_XML "</tt:SupportedPTZSpaces>"
        "<tt:MaximumNumberOfPresets>0</tt:MaximumNumberOfPresets>"
        "<tt:HomeSupported>false</tt:HomeSupported>"
        "</tptz:PTZNode>"
        "</tptz:%s></soap:Body></soap:Envelope>",
        singular ? "GetNodeResponse" : "GetNodesResponse",
        singular ? "GetNodeResponse" : "GetNodesResponse");
}

/* Real ONVIF ContinuousMove takes a Velocity{PanTilt{x,y}} and is meant to
 * keep moving until a Stop call or the operation's own Timeout elapses -
 * this is exactly what anyka_ptz_move_continuous does (drive toward a
 * far-away target in the requested direction, relying on the client's
 * own Stop call - e.g. on PTZ-button release - to actually halt it). No
 * cap is applied (removed 2026-08-06 per explicit user request - the
 * caller/operator is responsible for not holding a direction too long). */
static int handle_ptz_continuous_move(const char *body, size_t body_len, char *out,
                                       size_t out_size) {
    double pan_v = 0.0, tilt_v = 0.0;
    const char *pantilt = stristr(body, body_len, "PanTilt");
    if (pantilt) {
        const char *x = stristr(pantilt, (size_t)(body + body_len - pantilt), " x=\"");
        if (x) pan_v = atof(x + 4);
        const char *y = stristr(pantilt, (size_t)(body + body_len - pantilt), " y=\"");
        if (y) tilt_v = atof(y + 4);
    }

    int pan_dir = (pan_v > 0.0) ? 1 : (pan_v < 0.0) ? -1 : 0;
    int tilt_dir = (tilt_v > 0.0) ? 1 : (tilt_v < 0.0) ? -1 : 0;

    if (pan_dir != 0) {
        anyka_ptz_move_continuous(ANYKA_PTZ_AXIS_PAN, pan_dir);
    }
    if (tilt_dir != 0) {
        anyka_ptz_move_continuous(ANYKA_PTZ_AXIS_TILT, tilt_dir);
    }

    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope " SOAP_NS_DECLS ">"
        "<soap:Body><tptz:ContinuousMoveResponse/></soap:Body></soap:Envelope>");
}

static int handle_ptz_stop(char *out, size_t out_size) {
    anyka_ptz_stop(ANYKA_PTZ_AXIS_PAN);
    anyka_ptz_stop(ANYKA_PTZ_AXIS_TILT);
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope " SOAP_NS_DECLS ">"
        "<soap:Body><tptz:StopResponse/></soap:Body></soap:Envelope>");
}

static int handle_ptz_get_status(char *out, size_t out_size) {
    int pan_steps = 0, tilt_steps = 0;
    anyka_ptz_read_position(ANYKA_PTZ_AXIS_PAN, &pan_steps);
    anyka_ptz_read_position(ANYKA_PTZ_AXIS_TILT, &tilt_steps);

    char utc[32];
    utc_now_iso8601(utc, sizeof(utc));

    /* x/y below are raw step counts, NOT normalized to ONVIF's usual
     * [-1,1] space - the real firmware's steps-per-degree constant
     * ("cycle_steps") is unknown (see docs/ptz_motors.md), so no honest
     * normalization is possible yet. The `space` attribute is left off
     * entirely (it's optional in the ONVIF schema) rather than filled
     * with a non-URI placeholder like the previous "raw-steps" string -
     * a strict client may treat `space` as xs:anyURI and reject a
     * non-URI value, and reporting steps under a Generic-space URI would
     * be actively misleading about the value's actual meaning/range. */
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope " SOAP_NS_DECLS ">"
        "<soap:Body><tptz:GetStatusResponse><tptz:PTZStatus>"
        "<tt:Position><tt:PanTilt x=\"%d\" y=\"%d\"/></tt:Position>"
        "<tt:MoveStatus><tt:PanTilt>IDLE</tt:PanTilt></tt:MoveStatus>"
        "<tt:UtcTime>%s</tt:UtcTime>"
        "</tptz:PTZStatus></tptz:GetStatusResponse></soap:Body></soap:Envelope>",
        pan_steps, tilt_steps, utc);
}

/* ---------------------------------------------------------------------- *
 * Request dispatch - matches the SOAP operation by plain substring search
 * over the raw body, not real XML parsing (see this file's header comment
 * for why that's an acceptable tradeoff for this project's scope).
 * Checked in a fixed order; PTZ operations are checked first since their
 * names could otherwise collide with substrings of Media operation names
 * in principle (they don't currently, but keeps this robust to future
 * additions).
 * ---------------------------------------------------------------------- */
static int dispatch(const char *body, size_t body_len, char *out, size_t out_size) {
    if (stristr(body, body_len, "ContinuousMove")) {
        fprintf(stderr, "onvif: -> ContinuousMove\n");
        return handle_ptz_continuous_move(body, body_len, out, out_size);
    }
    if (stristr(body, body_len, "GetStatus")) {
        fprintf(stderr, "onvif: -> GetStatus\n");
        return handle_ptz_get_status(out, out_size);
    }
    if (stristr(body, body_len, "Stop")) {
        fprintf(stderr, "onvif: -> Stop\n");
        return handle_ptz_stop(out, out_size);
    }
    /* "GetNodes" checked before "GetNode" - the latter is a substring of
     * the former, so a GetNodes request body would also match "GetNode"
     * if checked first. "GetConfigurationOptions" before
     * "GetConfigurations" for the same reasoning, even though (confirmed
     * by inspection) neither is currently a substring of the other -
     * keeps this robust if either name ever changes. */
    if (stristr(body, body_len, "GetNodes")) {
        fprintf(stderr, "onvif: -> GetNodes\n");
        return handle_ptz_get_nodes(false, out, out_size);
    }
    if (stristr(body, body_len, "GetNode")) {
        fprintf(stderr, "onvif: -> GetNode\n");
        return handle_ptz_get_nodes(true, out, out_size);
    }
    if (stristr(body, body_len, "GetConfigurationOptions")) {
        fprintf(stderr, "onvif: -> GetConfigurationOptions\n");
        return handle_ptz_get_configuration_options(out, out_size);
    }
    if (stristr(body, body_len, "GetConfigurations")) {
        fprintf(stderr, "onvif: -> GetConfigurations\n");
        return handle_ptz_get_configurations(out, out_size);
    }
    if (stristr(body, body_len, "GetStreamUri")) {
        fprintf(stderr, "onvif: -> GetStreamUri\n");
        return handle_get_stream_uri(out, out_size);
    }
    if (stristr(body, body_len, "GetProfiles")) {
        fprintf(stderr, "onvif: -> GetProfiles\n");
        return handle_get_profiles(out, out_size);
    }
    if (stristr(body, body_len, "GetCapabilities")) {
        fprintf(stderr, "onvif: -> GetCapabilities\n");
        return handle_get_capabilities(out, out_size);
    }
    if (stristr(body, body_len, "GetSystemDateAndTime")) {
        fprintf(stderr, "onvif: -> GetSystemDateAndTime\n");
        return handle_get_system_date_and_time(out, out_size);
    }
    if (stristr(body, body_len, "GetDeviceInformation")) {
        fprintf(stderr, "onvif: -> GetDeviceInformation\n");
        return handle_get_device_information(out, out_size);
    }
    /* Unmatched - log a chunk of the raw body so an operation this
     * server doesn't recognize (rather than one it mishandles) can
     * actually be diagnosed from the log, not just inferred from client
     * behavior. Rate-limited-ish by nature (ONVIF control traffic is
     * low-frequency), no counter needed. */
    fprintf(stderr, "onvif: UNMATCHED operation, body[0..%zu]: %.*s\n",
            body_len < 300 ? body_len : (size_t)300, (int)(body_len < 300 ? body_len : 300),
            body);
    return soap_fault(out, out_size, "Unsupported operation");
}

/* ---------------------------------------------------------------------- *
 * Plain blocking HTTP/1.1 request/response, one connection at a time -
 * ONVIF control traffic is low-frequency/low-concurrency (a client
 * fetches a handful of things at startup, then mostly just PTZ commands),
 * unlike the RTSP server's need for many concurrent long-lived streaming
 * connections - no thread-per-client complexity needed here.
 * ---------------------------------------------------------------------- */
static void handle_http_connection(int fd) {
    struct timeval tv = {RECV_TIMEOUT_SEC, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    static char req_buf[REQUEST_BUF_SIZE];
    size_t len = 0;
    ssize_t n;

    /* Read until we have the full header block. */
    char *header_end = NULL;
    while (len < sizeof(req_buf) - 1) {
        n = recv(fd, req_buf + len, sizeof(req_buf) - 1 - len, 0);
        if (n <= 0) {
            close(fd);
            return;
        }
        len += (size_t)n;
        req_buf[len] = '\0';
        header_end = strstr(req_buf, "\r\n\r\n");
        if (header_end) {
            break;
        }
    }
    if (!header_end) {
        close(fd);
        return;
    }

    size_t header_len = (size_t)(header_end + 4 - req_buf);
    size_t body_have = len - header_len;

    long content_length = 0;
    const char *cl = stristr(req_buf, header_len, "Content-Length:");
    if (cl) {
        content_length = atol(cl + strlen("Content-Length:"));
    }

    /* Read any remaining body bytes not already captured above. */
    while (content_length > 0 && body_have < (size_t)content_length &&
           len < sizeof(req_buf) - 1) {
        n = recv(fd, req_buf + len, sizeof(req_buf) - 1 - len, 0);
        if (n <= 0) {
            break;
        }
        len += (size_t)n;
        body_have += (size_t)n;
    }

    const char *body = header_end + 4;
    size_t actual_body_len = len - header_len;

    static char resp_body[RESPONSE_BUF_SIZE];
    const char *http_status = "200 OK";
    int body_len;
    if (!onvif_auth_check(body, actual_body_len)) {
        http_status = "401 Unauthorized";
        body_len = soap_auth_fault(resp_body, sizeof(resp_body));
    } else {
        body_len = dispatch(body, actual_body_len, resp_body, sizeof(resp_body));
    }
    if (body_len < 0) {
        body_len = 0;
    }

    static char resp_buf[RESPONSE_BUF_SIZE + 256];
    int resp_len = snprintf(
        resp_buf, sizeof(resp_buf),
        "HTTP/1.1 %s\r\n"
        "Content-Type: application/soap+xml; charset=utf-8\r\n"
        "Content-Length: %d\r\n"
        "Connection: close\r\n"
        "\r\n"
        "%.*s",
        http_status, body_len, body_len, resp_body);

    if (resp_len > 0) {
        ssize_t total = 0;
        while (total < resp_len) {
            ssize_t sent = send(fd, resp_buf + total, (size_t)(resp_len - total), 0);
            if (sent <= 0) {
                break;
            }
            total += sent;
        }
    }

    close(fd);
}

static void *onvif_server_thread(void *arg) {
    (void)arg;

    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("onvif_server: socket");
        return NULL;
    }

    int reuse = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)g_http_port);

    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("onvif_server: bind");
        close(listen_fd);
        return NULL;
    }
    if (listen(listen_fd, 4) != 0) {
        perror("onvif_server: listen");
        close(listen_fd);
        return NULL;
    }

    fprintf(stderr, "onvif_server: listening on http://%s:%d/onvif/device_service\n",
            g_local_ip, g_http_port);

    for (;;) {
        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);
        int client_fd = accept(listen_fd, (struct sockaddr *)&client_addr, &client_len);
        if (client_fd < 0) {
            continue;
        }
        fprintf(stderr, "onvif: connection from %s:%d\n", inet_ntoa(client_addr.sin_addr),
                ntohs(client_addr.sin_port));
        int nodelay = 1;
        setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        handle_http_connection(client_fd);
    }

    return NULL; /* unreachable */
}

int onvif_server_start(int http_port, int rtsp_port, const char *onvif_user,
                        const char *onvif_password) {
    g_http_port = http_port;
    g_rtsp_port = rtsp_port;
    onvif_auth_configure(onvif_user, onvif_password);
    if (onvif_get_local_ip(g_local_ip, sizeof(g_local_ip)) != 0) {
        fprintf(stderr, "onvif_server: could not determine local IP, using 0.0.0.0\n");
    }

    pthread_t tid;
    if (pthread_create(&tid, NULL, onvif_server_thread, NULL) != 0) {
        fprintf(stderr, "onvif_server: failed to create thread\n");
        return -1;
    }
    pthread_detach(tid);
    return 0;
}
