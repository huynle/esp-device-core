#include "edc/esp/ota_runtime.h"
#if defined(ARDUINO)
#include <ArduinoOTA.h>
#include <new>
#include "edc/config_registry.h"

void OtaRuntime::begin(const OtaRuntimeInit& in, uint64_t nowMs) {
    identity_ = fota::DeviceIdentity{in.product->product, in.chip, in.board, in.version};
    // the channel this build may use: a production build never fetches dev, whatever is stored
    const char* channel = otaEffectiveChannel(in.cfg->ota_channel.c_str(), deviceRegistry().profile().allow_dev_channel);
    const fota::OtaConfig oc = otaBuildConfig(*in.product, in.hostList, in.chip, channel, manifestUrl_, sizeof manifestUrl_);
    const EdcCaBundle ca = edcCaBundle();
    fleet_ = new (fleetMem_) fota::EspFleetOta(oc, identity_, *in.hooks, ca.data, ca.len);
    FleetOtaEngine* engine = new (engineMem_) FleetOtaEngine(fleet_->ota());
    service_ = new (serviceMem_) OtaService(*engine, *in.host, *in.policy, channel);
    OtaAutoMode mode = OtaAutoMode::Off;
    if (!parseOtaAuto(in.cfg->ota_auto.c_str(), mode)) mode = OtaAutoMode::Off;     // validated at load; belt and braces
    service_->setAuto(mode, in.cfg->ota_interval_h);
    service_->begin(nowMs);
    edcLog().printf("[ota] fw %s, channel %s, auto %s every %u h\n", in.version, channel, otaAutoName(mode), (unsigned)in.cfg->ota_interval_h);
}

void LanOta::service(const CoreConfig& cfg, bool online, const std::function<void()>& onStart) {
    if (online && !started_ && !cfg.ota_password.empty()) {
        ArduinoOTA.setHostname(cfg.device_name.c_str());
        ArduinoOTA.setPassword(cfg.ota_password.c_str());
        if (onStart) ArduinoOTA.onStart([onStart]() { onStart(); });
        ArduinoOTA.begin();
        started_ = true;
    }
    if (started_) ArduinoOTA.handle();
}
#endif
