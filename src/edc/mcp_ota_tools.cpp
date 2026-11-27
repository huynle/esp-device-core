#include "edc/mcp_ota_tools.h"
#include <cstring>

namespace {
const char* const kStatusDesc =
    "Read the signed over-the-air update state: which device answers (device_id = its WiFi MAC, device_name), running version and slot, state (idle, checking, available, downloading, verifying, "
    "rebooting, pending_verify, ok, failed), progress while downloading, the last result (ok / rolled_back / refused / failed with a reason code), "
    "the available version found by the last check, the release channel, the auto-check settings and the versions rejected on this device "
    "(failed their self-test or rolled back; only ota_update with force retries them). Never contacts the network.";
const char* const kCheckDesc =
    "Fetch the release manifest for this device's channel from the firmware server, verify its signature and the policy checks "
    "(product, chip, board, channel, newer, anti-downgrade, https, allowed host) and report whether an update is available. "
    "Installs nothing. Blocks for up to about 30 s.";
const char* const kUpdateDesc =
    "Install the update that ota_check found. `version` must equal that verified available version exactly (no 'latest'). "
    "Returns immediately with started; the device then re-verifies the manifest, downloads and verifies the image in its main loop, and "
    "reboots by itself. Follow progress with ota_status; the connection drops during the reboot. If the new image fails its self-test or "
    "does not confirm itself in time it rolls back to the previous image automatically, and the device remembers that version as rejected "
    "(ota_status lists it): it is then refused with code rejected unless `force` is true.";
const char* const kForceDesc = "retry a version that previously failed its self-test or rolled back on this device";

void unavailable(ToolCall& call) {
    call.doc()["error"] = "this firmware has no OTA service attached";
    call.doc()["code"] = "ota_unavailable";
    call.reply(true);
}
} // namespace

bool OtaMcpTools::registerWith(McpServer& server) {
    bool ok = true;
    ok &= server.addTool({"ota_status", "Firmware update status", text_.status ? text_.status : kStatusDesc, true, false, false, false, nullptr,
                          &OtaMcpTools::runStatus, this});
    ok &= server.addTool({"ota_check", "Check for a firmware update", text_.check ? text_.check : kCheckDesc, false, false, true, true, nullptr,
                          &OtaMcpTools::runCheck, this});
    ok &= server.addTool({"ota_update", "Install a firmware update", text_.update ? text_.update : kUpdateDesc, false, true, false, true,
                          &OtaMcpTools::updateProps, &OtaMcpTools::runUpdate, this});
    return ok;
}

std::vector<Prop> OtaMcpTools::updateProps(void*) {
    return {propStr("version", true, "The exact version reported by ota_check, e.g. 0.4.1.", 32), propBoolDef("force", kForceDesc, false)};
}

void OtaMcpTools::runStatus(void* self, ToolCall& call) {
    IOtaApi* ota = ((OtaMcpTools*)self)->api_;
    if (!ota) return unavailable(call);
    char buf[OTA_STATUS_JSON_MAX];                  // the worst case (identity, longest fields, full rejected list) is tested to fit
    if (!ota->statusJson(buf, sizeof buf)) {
        call.doc()["error"] = "ota status does not fit the response buffer";
        call.doc()["code"] = "status_too_large";
        return call.reply(true);
    }
    call.replyStream([&buf](ByteOut& o) { o.raw(buf); }, false);
}

void OtaMcpTools::runCheck(void* self, ToolCall& call) {
    OtaMcpTools* t = (OtaMcpTools*)self;
    if (!t->api_) return unavailable(call);
    const OtaCallResult c = t->api_->check();
    JsonDocument& s = call.doc();
    s["update_available"] = c.update_available;
    if (c.update_available && c.available[0]) s["available_version"] = c.available; else s["available_version"] = nullptr;
    s["code"] = c.code;
    s["current_version"] = t->version_;
    // "already up to date" is an answer, not a failure; everything else (fetch, signature, policy, busy) is.
    const bool benign = c.ok || strcmp(c.code, "not_newer") == 0;
    if (!benign) s["error"] = std::string("update check failed: ") + c.code;
    if (*otaReasonText(c.code)) s["hint"] = otaReasonText(c.code);
    call.reply(!benign);
}

void OtaMcpTools::runUpdate(void* self, ToolCall& call) {
    OtaMcpTools* t = (OtaMcpTools*)self;
    if (!t->api_) return unavailable(call);
    const char* version = call.args["version"].as<const char*>();
    const bool force = call.args["force"] | false;
    const OtaCallResult u = t->api_->update(version, force);
    JsonDocument& s = call.doc();
    s["started"] = u.ok;
    s["code"] = u.code;
    if (u.forced) s["forced"] = true;
    if (*otaReasonText(u.code)) s["hint"] = otaReasonText(u.code);
    if (u.ok) {
        s["version"] = version;
        s["note"] = "Started: the device downloads in its main loop and reboots by itself when verified. Poll ota_status; "
                    "the tunnel drops during the reboot and the new image confirms itself after its self-test.";
        return call.reply(false);
    }
    s["error"] = u.detail[0] ? std::string(u.code) + ": " + u.detail : std::string(u.code);
    if (u.detail[0]) s["detail"] = u.detail;
    call.reply(true);
}
