// SPDX-FileCopyrightText: 2026 K_PU
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "crypto.h"

#define NOMINMAX
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <bcrypt.h>
#include <string>
#include <vector>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <limits>

#pragma comment(lib, "bcrypt.lib")

namespace ksbx {
namespace crypto {

namespace {

constexpr unsigned int RNG_MAX_ATTEMPTS = 3;
constexpr unsigned long RNG_USE_SYSTEM_PREFERRED = 0x00000002UL;

template<typename T>
void secure_clear(std::vector<T>& value)
{
    if (!value.empty())
        SecureZeroMemory(value.data(), value.size() * sizeof(T));
    value.clear();
}

std::wstring status_text(const wchar_t* operation, long status)
{
    wchar_t code[16]{};
    swprintf_s(code, _countof(code), L"0x%08lX",
               static_cast<unsigned long>(status));
    return std::wstring(operation) + L" (NTSTATUS " + code + L")";
}

void set_error(std::wstring* output, const std::wstring& message)
{
    if (output) *output = message;
}

} // namespace

#pragma region GcmCtx

bool GcmCtx::init(const std::vector<uint8_t>& keyBytes, std::wstring* error)
{
    free();
    lastError.clear();
    set_error(error, L"");

    auto fail = [&](const wchar_t* operation, NTSTATUS status) {
        free();
        lastError = status_text(operation, status);
        set_error(error, lastError);
        return false;
    };

    if (keyBytes.size() != 32) {
        lastError = L"AES-256-GCM initialization requires a 32-byte key.";
        set_error(error, lastError);
        return false;
    }

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    NTSTATUS status = BCryptOpenAlgorithmProvider(
        &hAlg, BCRYPT_AES_ALGORITHM, nullptr, 0);
    if (status != 0) return fail(L"BCryptOpenAlgorithmProvider(AES)", status);
    alg = hAlg;

    wchar_t mode[] = BCRYPT_CHAIN_MODE_GCM;
    status = BCryptSetProperty(hAlg, BCRYPT_CHAINING_MODE,
        reinterpret_cast<PUCHAR>(mode), sizeof(mode), 0);
    if (status != 0) return fail(L"BCryptSetProperty(AES-GCM mode)", status);

    DWORD cbData = 0;
    status = BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH,
        reinterpret_cast<PUCHAR>(&objLen), sizeof(objLen), &cbData, 0);
    if (status != 0) return fail(L"BCryptGetProperty(AES object length)", status);
    if (objLen == 0) return fail(L"BCryptGetProperty returned an empty AES key object", STATUS_INVALID_PARAMETER);
    obj.assign(objLen, 0);

    keyBlob.resize(sizeof(BCRYPT_KEY_DATA_BLOB_HEADER) + keyBytes.size());
    auto* header = reinterpret_cast<BCRYPT_KEY_DATA_BLOB_HEADER*>(keyBlob.data());
    header->dwMagic = BCRYPT_KEY_DATA_BLOB_MAGIC;
    header->dwVersion = BCRYPT_KEY_DATA_BLOB_VERSION1;
    header->cbKeyData = static_cast<ULONG>(keyBytes.size());
    memcpy(keyBlob.data() + sizeof(BCRYPT_KEY_DATA_BLOB_HEADER),
           keyBytes.data(), keyBytes.size());

    BCRYPT_KEY_HANDLE hKey = nullptr;
    status = BCryptImportKey(hAlg, nullptr, BCRYPT_KEY_DATA_BLOB, &hKey,
        obj.data(), objLen, keyBlob.data(), static_cast<ULONG>(keyBlob.size()), 0);
    if (status != 0) return fail(L"BCryptImportKey(AES-256-GCM)", status);

    key = hKey;
    valid = true;
    lastError.clear();
    set_error(error, L"");
    return true;
}

void GcmCtx::free()
{
    if (key) {
        BCryptDestroyKey(reinterpret_cast<BCRYPT_KEY_HANDLE>(key));
        key = nullptr;
    }
    if (alg) {
        BCryptCloseAlgorithmProvider(reinterpret_cast<BCRYPT_ALG_HANDLE>(alg), 0);
        alg = nullptr;
    }
    secure_clear(obj);
    secure_clear(keyBlob);
    objLen = 0;
    valid = false;
}

bool GcmCtx::encrypt(const std::vector<uint8_t>& plaintext,
                     std::vector<uint8_t>& out_nonce,
                     std::vector<uint8_t>& out_cipher,
                     std::wstring* error)
{
    secure_clear(out_nonce);
    secure_clear(out_cipher);
    lastError.clear();
    set_error(error, L"");

    auto fail = [&](const std::wstring& message) {
        secure_clear(out_nonce);
        secure_clear(out_cipher);
        lastError = message;
        set_error(error, lastError);
        return false;
    };

    if (!valid)
        return fail(L"AES-256-GCM encryption requested while the crypto context is not initialized.");

    std::wstring rngError;
    if (!random_bytes(out_nonce, 12, &rngError))
        return fail(L"Could not create the AES-GCM nonce: " + rngError);

    BCRYPT_KEY_HANDLE hKey = reinterpret_cast<BCRYPT_KEY_HANDLE>(key);
    std::vector<uint8_t> tag(16, 0);

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce = out_nonce.data();
    authInfo.cbNonce = static_cast<ULONG>(out_nonce.size());
    authInfo.pbTag = tag.data();
    authInfo.cbTag = static_cast<ULONG>(tag.size());

    if (plaintext.empty()) {
        // CNG documents NULL input + NULL output as the authenticated-encryption
        // zero-length operation. The tag is still produced and authenticates the
        // empty payload; avoid passing vector::data() when the vector is empty.
        ULONG written = 0;
        NTSTATUS status = BCryptEncrypt(hKey, nullptr, 0, &authInfo,
            nullptr, 0, nullptr, 0, &written, 0);
        if (status != 0)
            return fail(status_text(L"BCryptEncrypt(AES-GCM empty payload)", status));
        if (written != 0)
            return fail(L"BCryptEncrypt(AES-GCM empty payload) returned an unexpected ciphertext length.");
    } else {
        ULONG cipherLength = 0;
        NTSTATUS status = BCryptEncrypt(hKey,
            const_cast<PUCHAR>(plaintext.data()),
            static_cast<ULONG>(plaintext.size()),
            &authInfo, nullptr, 0, nullptr, 0, &cipherLength, 0);
        if (status != 0 && status != STATUS_BUFFER_TOO_SMALL)
            return fail(status_text(L"BCryptEncrypt(AES-GCM size query)", status));
        if (cipherLength == 0)
            return fail(L"BCryptEncrypt(AES-GCM size query) returned an empty output length.");

        out_cipher.assign(cipherLength, 0);
        ULONG written = 0;
        status = BCryptEncrypt(hKey,
            const_cast<PUCHAR>(plaintext.data()),
            static_cast<ULONG>(plaintext.size()),
            &authInfo, nullptr, 0, out_cipher.data(),
            static_cast<ULONG>(out_cipher.size()), &written, 0);
        if (status != 0)
            return fail(status_text(L"BCryptEncrypt(AES-GCM)", status));
        if (written != cipherLength)
            return fail(L"BCryptEncrypt(AES-GCM) returned an unexpected ciphertext length.");
    }

    out_cipher.insert(out_cipher.end(), tag.begin(), tag.end());
    secure_clear(tag);
    lastError.clear();
    set_error(error, L"");
    return true;
}

bool GcmCtx::decrypt(const std::vector<uint8_t>& nonce,
                     const std::vector<uint8_t>& cipher,
                     std::vector<uint8_t>& out_plain)
{
    secure_clear(out_plain);
    lastError.clear();

    auto fail = [&](const std::wstring& message) {
        secure_clear(out_plain);
        lastError = message;
        return false;
    };

    if (!valid)
        return fail(L"AES-256-GCM decryption requested while the crypto context is not initialized.");
    if (nonce.size() != 12)
        return fail(L"AES-256-GCM record has an invalid nonce length (expected 12 bytes).");
    if (cipher.size() < 16)
        return fail(L"AES-256-GCM record is truncated (authentication tag is missing).");

    BCRYPT_KEY_HANDLE hKey = reinterpret_cast<BCRYPT_KEY_HANDLE>(key);
    const size_t cipherLength = cipher.size() - 16;
    std::vector<uint8_t> tag(cipher.begin() + cipherLength, cipher.end());

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce = const_cast<PUCHAR>(nonce.data());
    authInfo.cbNonce = static_cast<ULONG>(nonce.size());
    authInfo.pbTag = tag.data();
    authInfo.cbTag = static_cast<ULONG>(tag.size());

    if (cipherLength == 0) {
        // With authenticated modes CNG accepts NULL input + NULL output to verify
        // the tag of a zero-length payload. This keeps the empty-password case
        // authenticated without relying on a possibly-null empty-vector buffer.
        ULONG written = 0;
        NTSTATUS status = BCryptDecrypt(hKey, nullptr, 0, &authInfo,
            nullptr, 0, nullptr, 0, &written, 0);
        if (status != 0)
            return fail(status_text(L"BCryptDecrypt(AES-GCM empty payload authentication)", status));
        if (written != 0)
            return fail(L"BCryptDecrypt(AES-GCM empty payload) returned an unexpected plaintext length.");
        lastError.clear();
        return true;
    }

    ULONG plainLength = 0;
    NTSTATUS status = BCryptDecrypt(hKey,
        const_cast<PUCHAR>(cipher.data()), static_cast<ULONG>(cipherLength),
        &authInfo, nullptr, 0, nullptr, 0, &plainLength, 0);
    if (status != 0 && status != STATUS_BUFFER_TOO_SMALL)
        return fail(status_text(L"BCryptDecrypt(AES-GCM size query)", status));

    out_plain.assign(plainLength, 0);
    ULONG written = 0;
    status = BCryptDecrypt(hKey,
        const_cast<PUCHAR>(cipher.data()), static_cast<ULONG>(cipherLength),
        &authInfo, nullptr, 0, out_plain.data(),
        static_cast<ULONG>(out_plain.size()), &written, 0);
    if (status != 0)
        return fail(status_text(L"BCryptDecrypt(AES-GCM authentication/decryption)", status));
    if (written != plainLength)
        return fail(L"BCryptDecrypt(AES-GCM) returned an unexpected plaintext length.");

    lastError.clear();
    return true;
}

#pragma endregion

#pragma region 密钥派生

bool derive_key(const std::wstring& password, const std::vector<uint8_t>& salt,
                uint32_t iterations, std::vector<uint8_t>& out_key,
                std::wstring* error)
{
    secure_clear(out_key);
    set_error(error, L"");
    if (salt.empty() || iterations == 0) {
        set_error(error, L"PBKDF2 requires a non-empty salt and a non-zero iteration count.");
        return false;
    }

    const int required = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
        password.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (required <= 0) {
        wchar_t code[16]{};
        swprintf_s(code, _countof(code), L"%lu", GetLastError());
        set_error(error, std::wstring(L"Could not convert the password to UTF-8 (Win32 error ") + code + L").");
        return false;
    }

    // Include the terminating NUL while converting; remove it only afterwards.
    // Allocating required-1 bytes while passing required caused a one-byte overwrite.
    std::string utf8Password(static_cast<size_t>(required), '\0');
    const int converted = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
        password.c_str(), -1, utf8Password.data(), required, nullptr, nullptr);
    if (converted != required) {
        SecureZeroMemory(utf8Password.data(), utf8Password.size());
        wchar_t code[16]{};
        swprintf_s(code, _countof(code), L"%lu", GetLastError());
        set_error(error, std::wstring(L"Could not convert the password to UTF-8 (Win32 error ") + code + L").");
        return false;
    }
    utf8Password.resize(static_cast<size_t>(required - 1));

    BCRYPT_ALG_HANDLE algorithm = nullptr;
    NTSTATUS status = BCryptOpenAlgorithmProvider(
        &algorithm, BCRYPT_SHA256_ALGORITHM, nullptr,
        BCRYPT_ALG_HANDLE_HMAC_FLAG);
    if (status != 0) {
        SecureZeroMemory(utf8Password.data(), utf8Password.size());
        set_error(error, status_text(L"BCryptOpenAlgorithmProvider(PBKDF2-HMAC-SHA256)", status));
        return false;
    }

    out_key.assign(32, 0);
    status = BCryptDeriveKeyPBKDF2(
        algorithm,
        reinterpret_cast<PUCHAR>(utf8Password.data()),
        static_cast<ULONG>(utf8Password.size()),
        const_cast<PUCHAR>(salt.data()),
        static_cast<ULONG>(salt.size()),
        static_cast<ULONGLONG>(iterations),
        out_key.data(),
        static_cast<ULONG>(out_key.size()),
        0);

    BCryptCloseAlgorithmProvider(algorithm, 0);
    SecureZeroMemory(utf8Password.data(), utf8Password.size());

    if (status != 0) {
        secure_clear(out_key);
        set_error(error, status_text(L"BCryptDeriveKeyPBKDF2(PBKDF2-HMAC-SHA256)", status));
        return false;
    }
    return true;
}

#pragma endregion

#pragma region 随机数

bool random_bytes_with_provider(std::vector<uint8_t>& out, size_t n,
                                RandomFillFunction fill, unsigned long flags,
                                std::wstring* error, unsigned int retry_delay_ms)
{
    secure_clear(out);
    set_error(error, L"");
    if (n == 0) return true;
    if (!fill) {
        set_error(error, L"Cryptographic random provider is unavailable (no RNG function was supplied).");
        return false;
    }
    if (n > static_cast<size_t>(std::numeric_limits<unsigned long>::max())) {
        set_error(error, L"Cryptographic random request exceeds the Windows RNG size limit.");
        return false;
    }

    out.assign(n, 0);
    long status = static_cast<long>(STATUS_UNSUCCESSFUL);
    for (unsigned int attempt = 1; attempt <= RNG_MAX_ATTEMPTS; ++attempt) {
        status = fill(nullptr, out.data(), static_cast<unsigned long>(n), flags);
        if (status == 0) return true;

        SecureZeroMemory(out.data(), out.size());
        if (attempt < RNG_MAX_ATTEMPTS && retry_delay_ms > 0)
            Sleep(retry_delay_ms * attempt);
    }

    wchar_t code[16]{};
    swprintf_s(code, _countof(code), L"0x%08lX",
               static_cast<unsigned long>(status));
    const std::wstring message =
        std::wstring(L"Windows cryptographic RNG failed after ")
        + std::to_wstring(RNG_MAX_ATTEMPTS)
        + L" attempts (last NTSTATUS " + code
        + L"). No random bytes were accepted; retry the operation.";
    secure_clear(out);
    set_error(error, message);
    return false;
}

bool random_bytes(std::vector<uint8_t>& out, size_t n, std::wstring* error)
{
    // BCRYPT_USE_SYSTEM_PREFERRED_RNG is the supported NULL-provider mode. It
    // avoids a cached provider handle and lets Windows manage provider recovery.
    return random_bytes_with_provider(
        out, n, reinterpret_cast<RandomFillFunction>(&BCryptGenRandom),
        RNG_USE_SYSTEM_PREFERRED, error);
}

#pragma endregion

} // namespace crypto
} // namespace ksbx