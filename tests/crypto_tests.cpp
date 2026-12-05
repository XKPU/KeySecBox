// SPDX-FileCopyrightText: 2026 K_PU
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "crypto.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int failures = 0;
int checks = 0;
int rngCalls = 0;
int failuresBeforeSuccess = 0;
long fakeFailureStatus = static_cast<long>(0xC0000001u);

void check(bool condition, const char* label)
{
    ++checks;
    if (!condition) {
        ++failures;
        std::printf("[FAIL] %s\n", label);
    }
}

long __stdcall fake_rng(void*, unsigned char* output,
                        unsigned long length, unsigned long)
{
    ++rngCalls;
    if (rngCalls <= failuresBeforeSuccess)
        return fakeFailureStatus;
    std::memset(output, 0xA5, length);
    return 0;
}

void test_rng_retries_then_succeeds()
{
    rngCalls = 0;
    failuresBeforeSuccess = 2;
    std::vector<uint8_t> output;
    std::wstring error;

    const bool ok = ksbx::crypto::random_bytes_with_provider(
        output, 24, fake_rng, 0, &error, 0);

    check(ok, "RNG succeeds when a later retry succeeds");
    check(rngCalls == 3, "RNG retries exactly until the third attempt");
    check(output.size() == 24, "successful RNG returns the requested byte count");
    check(std::all_of(output.begin(), output.end(),
                      [](uint8_t value) { return value == 0xA5; }),
          "successful RNG output comes from the successful attempt");
    check(error.empty(), "successful RNG clears any previous diagnostic");
}

void test_rng_exhaustion_is_fail_closed()
{
    rngCalls = 0;
    failuresBeforeSuccess = 99;
    std::vector<uint8_t> output{ 1, 2, 3, 4 };
    std::wstring error;

    const bool ok = ksbx::crypto::random_bytes_with_provider(
        output, 16, fake_rng, 0, &error, 0);

    check(!ok, "RNG reports failure after all attempts fail");
    check(rngCalls == 3, "RNG has a bounded maximum of three attempts");
    check(output.empty(), "failed RNG leaves no usable or stale output bytes");
    check(error.find(L"3 attempts") != std::wstring::npos,
          "RNG error includes the retry count");
    check(error.find(L"0xC0000001") != std::wstring::npos,
          "RNG error includes the final NTSTATUS");
}

void test_rng_rejects_missing_provider()
{
    std::vector<uint8_t> output{ 7, 8, 9 };
    std::wstring error;
    const bool ok = ksbx::crypto::random_bytes_with_provider(
        output, 8, nullptr, 0, &error, 0);

    check(!ok, "missing RNG provider is a hard failure");
    check(output.empty(), "missing provider clears pre-existing output");
    check(error.find(L"unavailable") != std::wstring::npos,
          "missing provider gives an actionable diagnostic");
}

void test_aes_gcm_round_trip_and_authentication()
{
    std::vector<uint8_t> key(32, 0x42);
    std::vector<uint8_t> plaintext{ 'K', 0, 'S', 'B', 'X', 0xFF };
    std::vector<uint8_t> nonce;
    std::vector<uint8_t> ciphertext;
    std::vector<uint8_t> recovered;
    std::wstring error;

    ksbx::crypto::GcmCtx context;
    check(context.init(key, &error), "AES-GCM context initializes");
    check(error.empty(), "successful context initialization clears diagnostics");

    check(context.encrypt(plaintext, nonce, ciphertext, &error),
          "AES-GCM encrypts a non-empty payload");
    check(nonce.size() == 12, "AES-GCM nonce is 96 bits");
    check(ciphertext.size() == plaintext.size() + 16,
          "AES-GCM ciphertext includes a 128-bit authentication tag");

    check(context.decrypt(nonce, ciphertext, recovered),
          "AES-GCM decrypts a valid authenticated payload");
    check(recovered == plaintext, "AES-GCM round trip preserves all bytes");

    if (!ciphertext.empty()) ciphertext[0] ^= 0x01;
    recovered.assign(3, 0xCC);
    check(!context.decrypt(nonce, ciphertext, recovered),
          "AES-GCM rejects a modified ciphertext");
    check(recovered.empty(), "failed AES-GCM authentication exposes no plaintext");
    check(!context.last_error().empty(),
          "AES-GCM authentication failure retains a diagnostic");
}

void test_aes_gcm_empty_payload_round_trip()
{
    std::vector<uint8_t> key(32, 0x24);
    const std::vector<uint8_t> plaintext;
    std::vector<uint8_t> nonce;
    std::vector<uint8_t> ciphertext;
    std::vector<uint8_t> recovered{ 0xCC };
    std::wstring error;

    ksbx::crypto::GcmCtx context;
    check(context.init(key, &error), "AES-GCM context initializes for empty payload");
    check(context.encrypt(plaintext, nonce, ciphertext, &error),
          "AES-GCM encrypts an empty payload");
    check(nonce.size() == 12, "empty payload still receives a 96-bit nonce");
    check(ciphertext.size() == 16,
          "empty payload is represented by its 128-bit authentication tag only");
    check(context.decrypt(nonce, ciphertext, recovered),
          "AES-GCM authenticates and decrypts an empty payload");
    check(recovered.empty(), "empty-payload round trip returns an empty plaintext");

    if (ciphertext.size() == 16) {
        ciphertext.back() ^= 0x01;
        recovered.assign(1, 0xCC);
        check(!context.decrypt(nonce, ciphertext, recovered),
              "AES-GCM rejects a modified tag for an empty payload");
        check(recovered.empty(),
              "failed empty-payload authentication exposes no plaintext");
        check(!context.last_error().empty(),
              "empty-payload authentication failure retains a diagnostic");
    } else {
        check(false, "empty-payload tamper test requires a tag-only ciphertext");
    }
}

void test_pbkdf2_unicode_password()
{
    const std::vector<uint8_t> salt(16, 0x39);
    std::vector<uint8_t> first, second;
    std::wstring error;

    const bool firstOk = ksbx::crypto::derive_key(
        L"KeySecBox-密码-🔐", salt, 600000, first, &error);
    const bool secondOk = ksbx::crypto::derive_key(
        L"KeySecBox-密码-🔐", salt, 600000, second, &error);

    check(firstOk && secondOk, "PBKDF2 accepts Unicode passwords");
    check(first.size() == 32, "PBKDF2 creates a 256-bit key");
    check(first == second, "PBKDF2 derivation is stable for the same inputs");
    check(error.empty(), "successful PBKDF2 clears diagnostics");
}

} // namespace

int main()
{
    test_rng_retries_then_succeeds();
    test_rng_exhaustion_is_fail_closed();
    test_rng_rejects_missing_provider();
    test_aes_gcm_round_trip_and_authentication();
    test_aes_gcm_empty_payload_round_trip();
    test_pbkdf2_unicode_password();

    std::printf("\n%d checks, %d failure(s)\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
