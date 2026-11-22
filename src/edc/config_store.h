// Config persistence driven by the registry: every registered setting is stored under its declared nvs_key with the storage type of
// its SettingType. The key/value backend is an interface (the device implements it on NVS Preferences; tests use a fake), so the
// mapping, the legacy-upgrade rules and the "power cut mid-write leaves no config rather than half a config" rule are host-tested.
// No Arduino headers.
#pragma once
#include <memory>
#include <string>
#include "edc/config_registry.h"

class IKvStore {
public:
    virtual ~IKvStore() = default;
    virtual bool begin(bool readOnly) = 0;           // opens the namespace; false: cannot
    virtual void end() = 0;
    virtual bool isKey(const char* key) = 0;
    virtual std::string getString(const char* key, const std::string& def) = 0;
    virtual bool getBool(const char* key, bool def) = 0;
    virtual uint8_t getU8(const char* key, uint8_t def) = 0;
    virtual uint16_t getU16(const char* key, uint16_t def) = 0;
    virtual uint32_t getU32(const char* key, uint32_t def) = 0;
    virtual size_t putString(const char* key, const std::string& v) = 0;   // returns bytes written, 0 on failure
    virtual size_t putBool(const char* key, bool v) = 0;
    virtual size_t putU8(const char* key, uint8_t v) = 0;
    virtual size_t putU16(const char* key, uint16_t v) = 0;
    virtual size_t putU32(const char* key, uint32_t v) = 0;
    virtual void remove(const char* key) = 0;
    virtual void clear() = 0;
};

constexpr uint8_t CONFIG_SCHEMA_VERSION = 1;          // value of the "ver" key

class RegistryConfigStore : public IConfigStore {
public:
    explicit RegistryConfigStore(IKvStore& kv) : kv_(kv) {}
    // `out` must already be the product's config type (default constructed): only the registered settings are written into it.
    bool load(CoreConfig& out) override;
    bool save(const CoreConfig& cfg) override;
    void erase() override;
private:
    IKvStore& kv_;
};
