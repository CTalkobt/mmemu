#pragma once

#include <cstdint>

/**
 * Interface for devices that produce audio output (e.g. VIC-I, SID, POKEY).
 *
 * Devices accumulate generated samples into an internal ring buffer during
 * tick(). The host audio system pulls samples on demand via pullSamples().
 * Samples are normalised floats in the range [-1.0, 1.0]: mono, or with
 * channels() 2 stereo frames, left then right. Whatever plays or records
 * them (GUI, CLI recordaudio, MCP) honours channels().
 */
class IAudioOutput {
public:
    virtual ~IAudioOutput() {}

    /**
     * The sample rate this device was configured to generate at.
     */
    virtual int nativeSampleRate() const = 0;

    /** 1 (mono) or 2 (stereo: pullSamples gives L, R, L, R ...). */
    virtual int channels() const { return 1; }

    /**
     * Pull up to maxSamples from the device's output ring buffer.
     * Writes float samples ([-1.0, 1.0]) to buffer; maxSamples and the
     * result count floats, a whole number of frames (channels() each).
     * @return Number of samples actually written (may be less than maxSamples).
     */
    virtual int pullSamples(float* buffer, int maxSamples) = 0;
};
