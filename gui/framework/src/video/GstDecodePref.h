#pragma once

// Decoder rank policy for every GStreamer pipeline we build.
//
// Hardware (the default): V4L2 decoders outrank the software ones, so
// decodebin auto-selects v4l2h264dec / v4l2h265dec.
// Software: V4L2 decoders are demoted to NONE, so the FFmpeg/libde265
// decoders win even where the hardware decoder exists.
//
// Ranks are registry-wide: call applyDecoderRanks() right after gst init
// and again on every pipeline build, so a Settings change applies to the
// next opened source and never disturbs a running one. The board builds
// with the real GStreamer headers; the GstMini.shim hosts have no
// registry API and no hardware decoders either, so the call is a no-op.

#include "DecodePref.h"

#if defined(EVISION_GST_HAVE_HEADERS) || defined(EVISION_HAS_GSTREAMER)

#include <gst/gst.h>

namespace evision::video {

inline bool isVideoDecoderFactory(GstElementFactory* factory)
{
    const gchar* klass = gst_element_factory_get_klass(factory);
    return klass != nullptr && std::strstr(klass, "Decoder") != nullptr
           && std::strstr(klass, "Video") != nullptr;
}

inline void applyDecoderRanks()
{
    GstRegistry* registry = gst_registry_get();
    if (registry == nullptr)
        return;
    const DecodeMode mode = decodeMode();
    GList* features =
        gst_registry_get_feature_list(registry, gst_element_factory_get_type());
    for (GList* item = features; item != nullptr; item = item->next) {
        auto* factory = GST_ELEMENT_FACTORY(item->data);
        if (factory == nullptr || !isVideoDecoderFactory(factory))
            continue;
        const gchar* name =
            gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory));
        if (name == nullptr)
            continue;
        const bool hardware = std::strncmp(name, "v4l2", 4) == 0;
        if (hardware) {
            gst_plugin_feature_set_rank(
                GST_PLUGIN_FEATURE(factory),
                mode == DecodeMode::Hardware ? GST_RANK_PRIMARY + 10
                                             : GST_RANK_NONE);
        } else if (std::strncmp(name, "avdec_", 6) == 0
                   || std::strncmp(name, "libde265", 8) == 0
                   || std::strncmp(name, "openh264", 8) == 0) {
            gst_plugin_feature_set_rank(
                GST_PLUGIN_FEATURE(factory),
                mode == DecodeMode::Software ? GST_RANK_PRIMARY + 10
                                             : GST_RANK_PRIMARY - 10);
        }
    }
    if (features != nullptr)
        gst_plugin_feature_list_free(features);
}

} // namespace evision::video

#else

namespace evision::video {

inline void applyDecoderRanks()
{
    // GstMini.shim build: no registry declarations, no hardware decoders.
}

} // namespace evision::video

#endif
