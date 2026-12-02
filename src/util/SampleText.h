/*
 *  Arstro DSP Library — a sound as text (REQ-drumfactory-6): mono, 16-bit little-endian, base64 — what a plugin's
 *  state and Solaris's `device draw` carry. Lossy once (16 bits), then exact: a sound read back and written again is
 *  the same text. Header-only, so a plugin, a DAW and their tests share the one codec.
 */
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace arstro
{
    namespace sampletext_detail
    {
        inline const char *alphabet() { return "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"; }
    }

    /** The samples as base64 of 16-bit PCM (clamped to ±1). */
    inline std::string encodePcm16(const std::vector<float> &mono)
    {
        const char *A = sampletext_detail::alphabet();
        std::string bytes;
        bytes.reserve(mono.size() * 2);
        for (float x : mono)
        {
            const uint16_t u = (uint16_t)(int16_t)std::lround(std::clamp((double)x, -1.0, 1.0) * 32767.0);
            bytes.push_back((char)(u & 0xFF));
            bytes.push_back((char)(u >> 8));
        }
        std::string out;
        out.reserve((bytes.size() + 2) / 3 * 4);
        for (size_t i = 0; i < bytes.size(); i += 3)
        {
            const uint32_t n = ((uint32_t)(uint8_t)bytes[i] << 16) | (i + 1 < bytes.size() ? (uint32_t)(uint8_t)bytes[i + 1] << 8 : 0) |
                               (i + 2 < bytes.size() ? (uint32_t)(uint8_t)bytes[i + 2] : 0);
            out += A[(n >> 18) & 63];
            out += A[(n >> 12) & 63];
            out += i + 1 < bytes.size() ? A[(n >> 6) & 63] : '=';
            out += i + 2 < bytes.size() ? A[n & 63] : '=';
        }
        return out;
    }

    /** Back: false when `text` holds a character base64 has not (padding is allowed only at its end). */
    inline bool decodePcm16(const std::string &text, std::vector<float> &mono)
    {
        int dec[256];
        std::fill(dec, dec + 256, -1);
        const char *A = sampletext_detail::alphabet();
        for (int i = 0; i < 64; ++i) dec[(unsigned char)A[i]] = i;
        std::string bytes;
        bytes.reserve(text.size() * 3 / 4);
        uint32_t acc = 0;
        int bits = 0;
        bool padding = false;
        for (char ch : text)
        {
            if (ch == '=') { padding = true; continue; }
            const int v = dec[(unsigned char)ch];
            if (v < 0 || padding) return false;
            acc = (acc << 6) | (uint32_t)v;
            bits += 6;
            if (bits >= 8) { bits -= 8; bytes.push_back((char)((acc >> bits) & 0xFF)); }
        }
        mono.resize(bytes.size() / 2);
        for (size_t i = 0; i < mono.size(); ++i)
            mono[i] = (float)((int16_t)(uint16_t)((uint8_t)bytes[2 * i] | ((uint16_t)(uint8_t)bytes[2 * i + 1] << 8)) / 32767.0);
        return true;
    }
}
