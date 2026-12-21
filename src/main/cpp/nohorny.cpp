// SPDX-License-Identifier: MIT
#include "nohorny.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <onnxruntime_cxx_api.h>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#ifdef __GLIBC__
#include <malloc.h>
#endif

// Matches the preprocessing of the ViT models, 224 by 224 images with .5 mean and std
static constexpr int INPUT_SIZE = 224;
static constexpr float INPUT_MEAN = 127.5f;
static constexpr float INPUT_SCALE = 1.0f / 127.5f;
static constexpr size_t PLANE_SIZE = static_cast<size_t>(INPUT_SIZE) * INPUT_SIZE;
static constexpr size_t TENSOR_SIZE = 3 * PLANE_SIZE;

struct nh_classifier {
    Ort::Session session;
    std::string input_name;
    std::string output_name;
    std::vector<float> input_buffer;
};

namespace {

thread_local std::optional<std::string> last_error;

// One shared ORT environment per process
Ort::Env& shared_env() {
    static Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "nohorny");
    return env;
}

// C++ exceptions must never cross the C boundary
template <typename R, typename F>
R guard(R fallback, F&& function) noexcept {
    try {
        return function();
    } catch (const std::exception& e) {
        last_error = e.what();
    } catch (...) {
        last_error = "Unknown native error";
    }
    return fallback;
}

#ifdef _WIN32
std::wstring to_ort_path(const char* path) {
    const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, nullptr, 0);
    if (needed <= 0) {
        throw std::runtime_error("Invalid UTF-8 model path");
    }
    std::wstring wide(static_cast<size_t>(needed - 1), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide.data(), needed) <= 0) {
        throw std::runtime_error("Failed to convert model path to UTF-16");
    }
    return wide;
}
#endif

struct Sample {
    int i0;
    int i1;
    float weight;
};

// Matches OpenCV INTER_LINEAR coordinate mapping: src = (dst + 0.5) * (src_len / dst_len) - 0.5
std::array<Sample, INPUT_SIZE> compute_samples(int src_len) {
    std::array<Sample, INPUT_SIZE> samples{};
    const double scale = static_cast<double>(src_len) / static_cast<double>(INPUT_SIZE);
    for (int dst = 0; dst < INPUT_SIZE; ++dst) {
        const double src = (static_cast<double>(dst) + 0.5) * scale - 0.5;
        int i0 = static_cast<int>(std::floor(src));
        float w = static_cast<float>(src - static_cast<double>(i0));
        int i1 = i0 + 1;
        if (i0 < 0) {
            i0 = 0;
            i1 = 0;
            w = 0.0f;
        } else if (i0 >= src_len - 1) {
            i0 = src_len - 1;
            i1 = src_len - 1;
            w = 0.0f;
        }
        samples[static_cast<size_t>(dst)] = Sample{i0, i1, w};
    }
    return samples;
}

// Bilinear resize from packed ARGB ints to 224x224 NCHW RGB float tensor normalized to [-1, 1]
void preprocess(const uint32_t* argb_pixels, int32_t width, int32_t height, float* out) {
    const auto xs = compute_samples(width);
    const auto ys = compute_samples(height);
    float* r_plane = out;
    float* g_plane = out + PLANE_SIZE;
    float* b_plane = out + 2 * PLANE_SIZE;

    for (int dy = 0; dy < INPUT_SIZE; ++dy) {
        const auto& sy = ys[static_cast<size_t>(dy)];
        const uint32_t* row0 = argb_pixels + static_cast<size_t>(sy.i0) * static_cast<size_t>(width);
        const uint32_t* row1 = argb_pixels + static_cast<size_t>(sy.i1) * static_cast<size_t>(width);
        const float wy1 = sy.weight;
        const float wy0 = 1.0f - wy1;
        const size_t dst_row = static_cast<size_t>(dy) * INPUT_SIZE;

        for (int dx = 0; dx < INPUT_SIZE; ++dx) {
            const auto& sx = xs[static_cast<size_t>(dx)];
            const uint32_t p00 = row0[sx.i0];
            const uint32_t p01 = row0[sx.i1];
            const uint32_t p10 = row1[sx.i0];
            const uint32_t p11 = row1[sx.i1];

            const float wx1 = sx.weight;
            const float wx0 = 1.0f - wx1;
            const float w00 = wy0 * wx0;
            const float w01 = wy0 * wx1;
            const float w10 = wy1 * wx0;
            const float w11 = wy1 * wx1;

            const float r = w00 * static_cast<float>((p00 >> 16) & 0xFFu)
                    + w01 * static_cast<float>((p01 >> 16) & 0xFFu)
                    + w10 * static_cast<float>((p10 >> 16) & 0xFFu)
                    + w11 * static_cast<float>((p11 >> 16) & 0xFFu);
            const float g = w00 * static_cast<float>((p00 >> 8) & 0xFFu)
                    + w01 * static_cast<float>((p01 >> 8) & 0xFFu)
                    + w10 * static_cast<float>((p10 >> 8) & 0xFFu)
                    + w11 * static_cast<float>((p11 >> 8) & 0xFFu);
            const float b = w00 * static_cast<float>(p00 & 0xFFu)
                    + w01 * static_cast<float>(p01 & 0xFFu)
                    + w10 * static_cast<float>(p10 & 0xFFu)
                    + w11 * static_cast<float>(p11 & 0xFFu);

            const size_t idx = dst_row + static_cast<size_t>(dx);
            r_plane[idx] = (r - INPUT_MEAN) * INPUT_SCALE;
            g_plane[idx] = (g - INPUT_MEAN) * INPUT_SCALE;
            b_plane[idx] = (b - INPUT_MEAN) * INPUT_SCALE;
        }
    }
}

void run_inference(nh_classifier& classifier, const float* input, std::vector<float>& logits_out) {
    static constexpr std::array<int64_t, 4> INPUT_SHAPE = {1, 3, INPUT_SIZE, INPUT_SIZE};
    const auto memory_info = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    auto input_tensor = Ort::Value::CreateTensor<float>(
            memory_info, const_cast<float*>(input), TENSOR_SIZE, INPUT_SHAPE.data(), INPUT_SHAPE.size());

    const char* input_names[] = {classifier.input_name.c_str()};
    const char* output_names[] = {classifier.output_name.c_str()};
    auto outputs = classifier.session.Run(
            Ort::RunOptions{nullptr}, input_names, &input_tensor, 1, output_names, 1);

    const auto& output = outputs.front();
    const auto info = output.GetTensorTypeAndShapeInfo();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
        throw std::runtime_error("Expected float32 model output tensor");
    }
    const size_t count = info.GetElementCount();
    const float* data = output.GetTensorData<float>();
    logits_out.assign(data, data + count);
}

} // namespace

nh_classifier* nh_classifier_create(const char* model_path) {
    return guard<nh_classifier*>(nullptr, [&] {
        if (model_path == nullptr || model_path[0] == '\0') {
            throw std::invalid_argument("Model path must not be empty");
        }
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(1);
        options.SetInterOpNumThreads(1);
        // Stay on standard ONNX ops; Level 2+ fuses into com.microsoft contrib ops omitted from operators.config
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_BASIC);

#ifdef _WIN32
        const auto ort_path = to_ort_path(model_path);
        Ort::Session session(shared_env(), ort_path.c_str(), options);
#else
        Ort::Session session(shared_env(), model_path, options);
#endif

        Ort::AllocatorWithDefaultOptions allocator;
        if (session.GetInputCount() < 1 || session.GetOutputCount() < 1) {
            throw std::runtime_error("Model must have at least one input and one output");
        }
        std::string input_name = session.GetInputNameAllocated(0, allocator).get();
        std::string output_name = session.GetOutputNameAllocated(0, allocator).get();

        auto classifier = std::make_unique<nh_classifier>(nh_classifier{
                std::move(session),
                std::move(input_name),
                std::move(output_name),
                std::vector<float>(TENSOR_SIZE, 0.0f),
        });

        // Warm up once while loading so any lazy initialization finishes upfront
        std::vector<float> warmup_logits;
        run_inference(*classifier, classifier->input_buffer.data(), warmup_logits);

#ifdef __GLIBC__
        // Loading leaves free memory scattered in the heap, glibc only returns it on demand
        malloc_trim(0);
#endif
        return classifier.release();
    });
}

int32_t nh_classifier_classify(
        nh_classifier* classifier,
        const uint32_t* argb_pixels,
        int32_t width,
        int32_t height,
        float* scores,
        int32_t capacity) {
    return guard<int32_t>(-1, [&] {
        if (classifier == nullptr) {
            throw std::invalid_argument("Classifier must not be null");
        }
        if (argb_pixels == nullptr || width <= 0 || height <= 0) {
            throw std::invalid_argument("Image pixels must be non-null with positive dimensions");
        }
        if (capacity < 0 || (capacity > 0 && scores == nullptr)) {
            throw std::invalid_argument("Invalid scores output buffer");
        }

        preprocess(argb_pixels, width, height, classifier->input_buffer.data());

        std::vector<float> logits;
        run_inference(*classifier, classifier->input_buffer.data(), logits);
        if (logits.empty()) {
            return 0;
        }

        const float max_logit = *std::max_element(logits.begin(), logits.end());
        if (!std::isfinite(max_logit)) {
            throw std::runtime_error("Model produced non-finite logits");
        }
        float sum = 0.0f;
        for (float& value : logits) {
            if (!std::isfinite(value)) {
                throw std::runtime_error("Model produced non-finite logits");
            }
            value = std::exp(value - max_logit);
            sum += value;
        }
        if (!std::isfinite(sum) || sum <= 0.0f) {
            throw std::runtime_error("Model produced non-finite probabilities");
        }
        const auto count = static_cast<int32_t>(logits.size());
        const int32_t to_write = std::min(count, capacity);
        for (int32_t i = 0; i < to_write; ++i) {
            scores[i] = logits[static_cast<size_t>(i)] / sum;
        }
        return count;
    });
}

void nh_classifier_close(nh_classifier* classifier) {
    delete classifier;
}

const char* nh_error_get(void) {
    return last_error ? last_error->c_str() : nullptr;
}

void nh_error_clear(void) {
    last_error.reset();
}
