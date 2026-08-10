#include "qoi_codec.hh"

#define QOI_IMPLEMENTATION
#include "qoi.h"

QoiEncodeResult QoiCodec::encode(
    const uint8_t* pixels,
    uint32_t width,
    uint32_t height,
    uint32_t channels)
{
    QoiEncodeResult result;
    if (!pixels || width == 0 || height == 0 || (channels != 3 && channels != 4)) {
        return result;  // empty = failure
    }

    qoi_desc desc;
    desc.width      = static_cast<unsigned int>(width);
    desc.height     = static_cast<unsigned int>(height);
    desc.channels   = static_cast<unsigned char>(channels);
    desc.colorspace = QOI_SRGB;

    int encoded_size = 0;
    void* encoded = qoi_encode(pixels, &desc, &encoded_size);
    if (!encoded || encoded_size <= 0) {
        return result;
    }

    result.data.assign(
        static_cast<const uint8_t*>(encoded),
        static_cast<const uint8_t*>(encoded) + encoded_size);
    result.width    = width;
    result.height   = height;
    result.channels = channels;

    free(encoded);
    return result;
}

QoiDecodeResult QoiCodec::decode(const uint8_t* data, size_t size)
{
    QoiDecodeResult result;
    if (!data || size == 0) {
        return result;
    }

    qoi_desc desc;
    void* pixels = qoi_decode(data, static_cast<int>(size), &desc, 3);  // force RGB output
    if (!pixels) {
        return result;
    }

    // qoi_decode allocates w*h*3 bytes when 3-channel output is requested,
    // regardless of desc.channels (which comes from the file header and may
    // be 4). Use the requested channel count, not desc.channels, to avoid an
    // out-of-bounds read when decoding 4-channel QOI files.
    size_t pixel_bytes = static_cast<size_t>(desc.width) *
                         static_cast<size_t>(desc.height) *
                         3;

    result.pixels.assign(
        static_cast<const uint8_t*>(pixels),
        static_cast<const uint8_t*>(pixels) + pixel_bytes);
    result.width    = static_cast<uint32_t>(desc.width);
    result.height   = static_cast<uint32_t>(desc.height);
    result.channels = 3;

    free(pixels);
    return result;
}
