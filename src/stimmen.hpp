#pragma once
#include <array>
#include <cstdint>
#include "voice_variant.hpp"

namespace stimmen {
struct Voice {
    const wchar_t* id;
    const wchar_t* label;
    const wchar_t* model;
    std::uint32_t sampleRate;
    voice_variant::Style style;
};
inline constexpr std::array<Voice, 4> choices{{
    {L"karlsson", L"Karlsson", L"stimmen/karlsson.onnx", 16000, voice_variant::Style::original},
    {L"karlssina", L"Karlssina", L"stimmen/karlsson.onnx", 16000, voice_variant::Style::karlssina},
    {L"thorsten", L"Thorsten", L"voice.onnx", 22050, voice_variant::Style::original},
    {L"thorsina", L"Thorsina", L"voice.onnx", 22050, voice_variant::Style::thorsina}
}};
}
