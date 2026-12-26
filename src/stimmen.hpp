#pragma once
#include <array>
#include <cstdint>
#include <string>
#include "voice_variant.hpp"

namespace stimmen {
struct Voice {
    std::wstring id, label, model;
    std::uint32_t sampleRate;
    voice_variant::Style style;
    bool english = false;
};
inline const std::array<Voice, 5> choices{{
    {L"karlsson", L"Karlsson", L"stimmen/karlsson.onnx", 16000, voice_variant::Style::original},
    {L"karlssina", L"Karlssina", L"stimmen/karlsson.onnx", 16000, voice_variant::Style::karlssina},
    {L"thorsten", L"Thorsten", L"voice.onnx", 22050, voice_variant::Style::original},
    {L"thorsina", L"Thorsina", L"voice.onnx", 22050, voice_variant::Style::thorsina},
    {L"ljspeech", L"LJ Speech", L"stimmen/en_US-ljspeech-medium.onnx", 22050, voice_variant::Style::original, true}
}};
}
