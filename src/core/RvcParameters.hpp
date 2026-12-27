#pragma once

#include <cstdint>

namespace rvc {

enum ParameterId : uint32_t {
    kParamEngine = 0,
    kParamPitch,
    kParamFormant,
    kParamIndexRate,
    kParamRmsMix,
    kParamThreshold,
    kParamBlockMs,
    kParamCrossfadeMs,
    kParamExtraMs,
    kParamF0Method,
    kParamDryWet,
    kParamOutputGain,
    kParamGpuPriority,
    kParamMaxLatencyMs,
    kParamStatus,
    kParamInferMs,
    kParamDroppedBlocks,
    kParameterCount
};

enum StateId : uint32_t {
    kStateModelPath = 0,
    kStateIndexPath,
    kStateRvcRoot,
    kStatePythonPath,
    kStateCount
};

enum WorkerStatus : int {
    kStatusOff = 0,
    kStatusStarting = 1,
    kStatusLoading = 2,
    kStatusReady = 3,
    kStatusError = 4
};

} // namespace rvc
