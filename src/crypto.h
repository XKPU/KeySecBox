// SPDX-FileCopyrightText: 2026 K_PU
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <string>
#include <vector>
#include <cstdint>

namespace ksbx {
namespace crypto {

#pragma region 密钥与随机数

// PBKDF2-HMAC-SHA256 派生密钥（防暴力破解，建议 iterations >= 600000）
bool derive_key(const std::wstring& password, const std::vector<uint8_t>& salt,
                uint32_t iterations, std::vector<uint8_t>& out_key,
                std::wstring* error = nullptr);

// BCryptGenRandom-compatible callback. Kept in the internal crypto header so retry
// behavior can be tested with a deterministic provider without touching the OS RNG.
using RandomFillFunction = long (__stdcall *)(void*, unsigned char*, unsigned long, unsigned long);

// Bounded retry helper. Returns false with a detailed NTSTATUS message after exhaustion.
bool random_bytes_with_provider(std::vector<uint8_t>& out, size_t n,
                                RandomFillFunction fill, unsigned long flags,
                                std::wstring* error = nullptr,
                                unsigned int retry_delay_ms = 10);

// Generate cryptographically secure random bytes using the Windows system-preferred RNG.
bool random_bytes(std::vector<uint8_t>& out, size_t n, std::wstring* error = nullptr);

#pragma endregion

#pragma region AES-256-GCM

// 缓存算法句柄与密钥句柄，避免重复 Open/Import（性能关键）。
struct GcmCtx {
    void* alg = nullptr;         // BCRYPT_ALG_HANDLE
    void* key = nullptr;         // BCRYPT_KEY_HANDLE
    unsigned long objLen = 0;
    std::vector<uint8_t> obj;
    std::vector<uint8_t> keyBlob; // 已导入密钥 blob（供重新导入）
    bool valid = false;
    std::wstring lastError;

    GcmCtx() = default;
    GcmCtx(const GcmCtx&) = delete;
    GcmCtx& operator=(const GcmCtx&) = delete;
    // 移动语义：移交 BCrypt 句柄所有权，避免双释放
    GcmCtx(GcmCtx&& o) noexcept : alg(o.alg), key(o.key), objLen(o.objLen),
        obj(std::move(o.obj)), keyBlob(std::move(o.keyBlob)), valid(o.valid), lastError(std::move(o.lastError))
    {
        o.alg = nullptr; o.key = nullptr; o.objLen = 0; o.valid = false;
    }
    GcmCtx& operator=(GcmCtx&& o) noexcept
    {
        if (this != &o) {
            free();
            alg = o.alg; key = o.key; objLen = o.objLen;
            obj = std::move(o.obj); keyBlob = std::move(o.keyBlob);
            valid = o.valid;
            lastError = std::move(o.lastError);
            o.alg = nullptr; o.key = nullptr; o.objLen = 0; o.valid = false;
        }
        return *this;
    }
    ~GcmCtx() { free(); }

    bool init(const std::vector<uint8_t>& keyBytes, std::wstring* error = nullptr);
    void free();
    bool ok() const { return valid; }
    const std::wstring& last_error() const { return lastError; }

    // 加密：输出 nonce(12) + ciphertext + tag(16)
    bool encrypt(const std::vector<uint8_t>& plaintext,
                 std::vector<uint8_t>& out_nonce, std::vector<uint8_t>& out_cipher,
                 std::wstring* error = nullptr);
    // 解密：cipher 末尾含 16 字节 tag；tag 校验通过返回 true
    bool decrypt(const std::vector<uint8_t>& nonce,
                 const std::vector<uint8_t>& cipher, std::vector<uint8_t>& out_plain);
};

#pragma endregion

} // namespace crypto
} // namespace ksbx
