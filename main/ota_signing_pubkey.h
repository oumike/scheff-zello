#pragma once

// Public half of ota_signing_key.pem (kept out of git; the release workflow
// has it as the OTA_SIGNING_KEY secret). Updates signed with any other key are
// refused. After changing keys, regenerate it from
// `openssl ec -in ota_signing_key.pem -pubout`; devices running the old key
// then need one USB flash.
#define OTA_SIGNING_PUBKEY_PEM \
    "-----BEGIN PUBLIC KEY-----\n" \
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEF3TiD/fQCrJXw9QF8tXo6OIAz9tJ\n" \
    "ao727Yph3z9YwuAAnKkyEBhJiUsOCMkw7PkpKB3W/KWgbryXfgy/m103+w==\n" \
    "-----END PUBLIC KEY-----\n"
